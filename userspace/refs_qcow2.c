// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_qcow2.c - qcow2 images (spec 021 FR-003), from QEMU's public
 * "Qcow2 Image File Format" (docs/interop/qcow2.rst): versions 2 and 3,
 * zero clusters, compressed clusters (deflate, zstd), extended L2 entries
 * with subclusters, backing files. Refcounts, snapshots and bitmaps are
 * not read: a reader needs only the active L1/L2 tables.
 *
 * Refused (spec 021 Story 4): encryption, external data files, the
 * corrupt bit and any unknown incompatible feature bit. A table entry
 * with reserved bits set, or pointing outside the file, fails the read of
 * its range with -EIO.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef REFS_HAVE_ZLIB
#include <zlib.h>
#endif
#ifdef REFS_HAVE_ZSTD
#include <zstd.h>
#endif

#include "refs_img_int.h"

#define QC_V2_HDR		72
#define QC_V3_HDR_MIN		104
#define QC_MAX_L1_BYTES		(32ULL << 20)	/* QEMU's own limit */
#define QC_MAX_BACKING		1023

#define QC_INCOMPAT_DIRTY	0x01ULL
#define QC_INCOMPAT_CORRUPT	0x02ULL
#define QC_INCOMPAT_DATA_FILE	0x04ULL
#define QC_INCOMPAT_COMPRESS	0x08ULL
#define QC_INCOMPAT_EXTL2	0x10ULL
#define QC_INCOMPAT_KNOWN	0x1FULL

#define QC_EXT_END		0x00000000
#define QC_EXT_BACKING_FMT	0xE2792ACA

#define QC_OFF_MASK		0x00FFFFFFFFFFFE00ULL	/* bits 9-55 */
#define QC_L1_RESERVED		0x7F000000000001FFULL	/* 0-8, 56-62 */
#define QC_L2_RESERVED		0x3F000000000001FEULL	/* 1-8, 56-61 */
#define QC_COPIED		0x8000000000000000ULL
#define QC_COMPRESSED		0x4000000000000000ULL
#define QC_ZERO			1ULL

enum { QC_DEFLATE, QC_ZSTD };

struct qcow2 {
	u32 version;
	u32 cbits;
	u32 csize;
	u64 vsize;
	u32 l1_size;
	u64 *l1;
	bool ext_l2;
	u32 esize;		/* bytes per L2 entry: 8 or 16 */
	u32 l2_entries;
	u32 sub;		/* subcluster size (extended L2) */
	int ctype;
	void *zs;		/* z_stream or ZSTD_DCtx */
	u8 *cin;		/* compressed bytes of one cluster */
	u32 cin_size;
};

static int qc_map(struct img *im, u64 voff, u64 maxlen, struct img_ext *e)
{
	struct qcow2 *q = im->fmt;
	u64 cl = voff >> q->cbits, in = voff & (q->csize - 1), l1e, l2off;
	u64 ent, bmp = 0, host;
	u32 l1i = (u32)(cl / q->l2_entries), l2i = (u32)(cl % q->l2_entries);
	u8 raw[16];
	int ret;

	e->len = img_min(maxlen, q->csize - in);
	if (l1i >= q->l1_size)
		return -EIO;
	l1e = q->l1[l1i];
	if (l1e & QC_L1_RESERVED)
		return -EIO;
	l2off = l1e & QC_OFF_MASK;
	if (!l2off) {
		e->kind = IMG_PARENT;
		return 0;
	}
	if (l2off & (q->csize - 1) || l2off > im->fsize - q->csize)
		return -EIO;
	ret = img_tc_read(im, l2off + (u64)l2i * q->esize, raw, q->esize);
	if (ret)
		return ret;
	ent = img_be64(raw);
	if (q->ext_l2)
		bmp = img_be64(raw + 8);
	if (ent & QC_COMPRESSED) {
		u32 x = 62 - (q->cbits - 8);
		u64 nsec = (ent >> x) & ((1ULL << (62 - x)) - 1);
		u64 clen;

		if (bmp)
			return -EIO;
		e->kind = IMG_COMP;
		e->coff = ent & ((1ULL << x) - 1);
		clen = (nsec + 1) * 512 - (e->coff & 511);
		if (clen > q->cin_size)
			return -EIO;
		e->clen = (u32)clen;
		e->cbase = voff - in;
		return 0;
	}
	if (ent & QC_L2_RESERVED)
		return -EIO;
	host = ent & QC_OFF_MASK;
	if (host & (q->csize - 1))
		return -EIO;
	if (q->ext_l2) {
		u32 s = (u32)(in / q->sub);
		bool alloc = bmp >> s & 1, zero = bmp >> (32 + s) & 1;

		if (ent & QC_ZERO || (alloc && zero) || (alloc && !host))
			return -EIO;
		e->len = img_min(e->len, q->sub - in % q->sub);
		if (zero) {
			e->kind = IMG_ZERO;
		} else if (alloc) {
			e->kind = IMG_DATA;
			e->foff = host + in;
		} else {
			e->kind = IMG_PARENT;
		}
		return 0;
	}
	if (ent & QC_ZERO) {
		if (q->version < 3)
			return -EIO;
		e->kind = IMG_ZERO;
		return 0;
	}
	if (!host) {
		if (ent & QC_COPIED)	/* only valid with an external data file */
			return -EIO;
		e->kind = IMG_PARENT;
		return 0;
	}
	e->kind = IMG_DATA;
	e->foff = host + in;
	return 0;
}

static int qc_inflate(struct img *im, const struct img_ext *e, u8 *out)
{
	struct qcow2 *q = im->fmt;
	u32 clen = e->clen;
	int ret;

	if (e->coff >= im->fsize)
		return -EIO;
	if (clen > im->fsize - e->coff)	/* the last sector may be short */
		clen = (u32)(im->fsize - e->coff);
	if (!q->zs) {
		refs_err_ratelimited("qcow2: a %s-compressed cluster, built without %s",
				     q->ctype == QC_ZSTD ? "zstd" : "deflate",
				     q->ctype == QC_ZSTD ? "libzstd" : "zlib");
		return -EOPNOTSUPP;
	}
	ret = img_fread(im, e->coff, q->cin, clen);
	if (ret)
		return ret;
	switch (q->ctype) {
#ifdef REFS_HAVE_ZLIB
	case QC_DEFLATE: {
		z_stream *zs = q->zs;

		if (inflateReset(zs) != Z_OK)
			return -EIO;
		zs->next_in = q->cin;
		zs->avail_in = clen;
		zs->next_out = out;
		zs->avail_out = q->csize;
		ret = inflate(zs, Z_FINISH);
		/* the data may end inside its last sector: a full cluster is
		 * what counts, with or without the stream's end marker
		 */
		if ((ret != Z_STREAM_END && ret != Z_OK && ret != Z_BUF_ERROR) ||
		    zs->avail_out)
			return -EIO;
		return 0;
	}
#endif
#ifdef REFS_HAVE_ZSTD
	case QC_ZSTD: {
		ZSTD_inBuffer in = { q->cin, clen, 0 };
		ZSTD_outBuffer o = { out, q->csize, 0 };
		size_t r;

		if (ZSTD_isError(ZSTD_DCtx_reset(q->zs,
						 ZSTD_reset_session_only)))
			return -EIO;
		while (o.pos < o.size) {
			size_t before_in = in.pos, before_out = o.pos;

			r = ZSTD_decompressStream(q->zs, &o, &in);
			if (ZSTD_isError(r))
				return -EIO;
			if (in.pos == before_in && o.pos == before_out)
				return -EIO;	/* input ended early */
		}
		return 0;
	}
#endif
	}
	return -EIO;
}

static void qc_release(struct img *im)
{
	struct qcow2 *q = im->fmt;

	if (!q)
		return;
#ifdef REFS_HAVE_ZLIB
	if (q->zs && q->ctype == QC_DEFLATE) {
		inflateEnd(q->zs);
		free(q->zs);
	}
#endif
#ifdef REFS_HAVE_ZSTD
	if (q->zs && q->ctype == QC_ZSTD)
		ZSTD_freeDCtx(q->zs);
#endif
	free(q->l1);
	free(q->cin);
	free(q);
}

static const struct img_ops qc_ops = {
	.map = qc_map,
	.inflate = qc_inflate,
	.release = qc_release,
};

static int codec_init(struct img_open *o, struct qcow2 *q)
{
	switch (q->ctype) {
	case QC_DEFLATE:
#ifdef REFS_HAVE_ZLIB
	{
		z_stream *zs = calloc(1, sizeof(*zs));

		if (!zs)
			return -ENOMEM;
		if (inflateInit2(zs, -15) != Z_OK) {
			free(zs);
			return -ENOMEM;
		}
		q->zs = zs;
		return 0;
	}
#else
		return 0;	/* refused per cluster, when one is read */
#endif
	case QC_ZSTD:
#ifdef REFS_HAVE_ZSTD
		q->zs = ZSTD_createDCtx();
		return q->zs ? 0 : -ENOMEM;
#else
		return 0;	/* refused per cluster, when one is read */
#endif
	}
	return -EINVAL;
}

/*
 * Header extensions from @off to the end of the first cluster: only the
 * backing file format is used; every extension is bounds-checked.
 */
static int read_exts(struct img_open *o, const u8 *c, u32 off, u32 csize,
		     char *bfmt, size_t bfmt_len)
{
	while (off + 8 <= csize) {
		u32 type = img_be32(c + off), len = img_be32(c + off + 4);
		u32 pad;

		if (type == QC_EXT_END)
			return 0;
		if (len > csize - off - 8)
			return img_fail(o, -REFS_EFSCORRUPTED,
					"qcow2: header extension outside the header");
		if (type == QC_EXT_BACKING_FMT) {
			if (!len || len >= bfmt_len)
				return img_fail(o, -REFS_EFSCORRUPTED,
						"qcow2: backing format name");
			memcpy(bfmt, c + off + 8, len);
			bfmt[len] = 0;
		}
		pad = (len + 7) & ~7U;
		if (pad > csize - off - 8)
			return 0;
		off += 8 + pad;
	}
	return 0;
}

static int open_backing(struct img *im, struct img_open *o, const u8 *c,
			const char *bfmt)
{
	u64 boff = img_be64(c + 8);
	u32 blen = img_be32(c + 16), n, i;
	char name[QC_MAX_BACKING + 1];
	struct img_path cand[2];
	const char *cands[2];
	struct refs_img_info pinfo;
	bool raw = false, given;
	int ret;

	if (!boff)
		return 0;
	if (!blen || blen > QC_MAX_BACKING || boff > im->file->size ||
	    blen > im->file->size - boff)
		return img_fail(o, -REFS_EFSCORRUPTED,
				"qcow2: backing file name outside the image");
	ret = img_fread(im, boff, name, blen);
	if (ret)
		return ret;
	name[blen] = 0;
	if (strlen(name) != blen || !strncmp(name, "json:", 5) ||
	    strstr(name, "://"))
		return img_fail(o, -EOPNOTSUPP,
				"qcow2: backing file is not a plain file name");
	if (bfmt[0]) {
		if (!strcmp(bfmt, "raw"))
			raw = true;
		else if (strcmp(bfmt, "qcow2") && strcmp(bfmt, "vpc") &&
			 strcmp(bfmt, "vhdx"))
			return img_fail(o, -EOPNOTSUPP,
					"qcow2: backing file format %s", bfmt);
	}
	/*
	 * A name stored in an image may point anywhere on the host (review
	 * findings 2 and 17): a raw backing file only when given by hand
	 * (--parent); the folder rule is applied in img_open_parent()
	 */
	given = img_parent_given(o);
	if (raw && !given)
		return img_fail(o, -EOPNOTSUPP,
				"qcow2: backing file %s is stored as raw (give it with --parent to read it)",
				name);
	/* the folder rule is the image layer's, for every format (N1) */
	n = (u32)img_parent_paths(o, name, false, cand, 2);
	for (i = 0; i < n; i++)
		cands[i] = cand[i].p;
	ret = img_open_parent(o, cands, n, raw, &im->parent, &pinfo);
	if (ret)
		return ret;
	/* without a format name a backing file must be an image: a plain file
	 * as raw only when given by hand (--parent), never from a name stored
	 * in an image (it could name any file)
	 */
	if (!bfmt[0] && pinfo.format == REFS_IMG_RAW && !given)
		return img_fail(o, -EOPNOTSUPP,
				"qcow2: backing file %s has no format name and is no image (give it with --parent to read it as raw)",
				name);
	if (bfmt[0] && !raw &&
	    ((!strcmp(bfmt, "qcow2") && pinfo.format != REFS_IMG_QCOW2) ||
	     (!strcmp(bfmt, "vhdx") && pinfo.format != REFS_IMG_VHDX &&
	      pinfo.format != REFS_IMG_VHDX_DIFF) ||
	     (!strcmp(bfmt, "vpc") && pinfo.format != REFS_IMG_VHD_FIXED &&
	      pinfo.format != REFS_IMG_VHD_DYNAMIC &&
	      pinfo.format != REFS_IMG_VHD_DIFF)))
		return img_fail(o, -REFS_EFSCORRUPTED,
				"qcow2: backing file is %s, not %s",
				refs_img_format_name(pinfo.format), bfmt);
	img_info_chain(o->info, &pinfo);
	return 0;
}

/**
 * refs_qcow2_open() - open a qcow2 image
 * @file: the image file; owned from now on, also on failure
 * @o: the open
 * @out: the virtual disk
 *
 * Return: 0, or a negative errno with the reason in @o->info->msg.
 */
int refs_qcow2_open(struct refs_dev *file, struct img_open *o,
		    struct refs_dev **out)
{
	struct refs_img_info *info = o->info;
	u64 incompat = 0, l1_off, need, l1_bytes, i;
	u32 hlen = QC_V2_HDR, crypt;
	char bfmt[64] = "";
	struct qcow2 *q;
	struct img *im;
	u8 h[QC_V3_HDR_MIN + 8] = { 0 }, *c = NULL;
	int ret;

	q = calloc(1, sizeof(*q));
	if (!q) {
		refs_dev_put(file);
		return -ENOMEM;
	}
	ret = img_create(file, o, &qc_ops, q, 0, &im);
	if (ret)
		return ret;
	info->format = REFS_IMG_QCOW2;
	ret = -REFS_EFSCORRUPTED;
	if (im->fsize < QC_V2_HDR ||
	    img_fread(im, 0, h, img_min(sizeof(h), im->fsize)))
		goto bad_hdr;
	q->version = img_be32(h + 4);
	q->cbits = img_be32(h + 20);
	q->vsize = img_be64(h + 24);
	crypt = img_be32(h + 32);
	q->l1_size = img_be32(h + 36);
	l1_off = img_be64(h + 40);
	if (q->version != 2 && q->version != 3) {
		ret = img_fail(o, -EOPNOTSUPP, "qcow2 version %u", q->version);
		goto fail;
	}
	if (q->cbits < 9 || q->cbits > 21)
		goto bad_hdr;
	q->csize = 1U << q->cbits;
	if (q->version == 3) {
		incompat = img_be64(h + 72);
		hlen = img_be32(h + 100);
		if (hlen < QC_V3_HDR_MIN || hlen % 8 || hlen > q->csize)
			goto bad_hdr;
	}
	if (q->csize > im->fsize)
		goto bad_hdr;
	if (crypt) {
		ret = img_fail(o, -EOPNOTSUPP, "encrypted qcow2 (method %u)",
			       crypt);
		goto fail;
	}
	if (incompat & ~QC_INCOMPAT_KNOWN) {
		ret = img_fail(o, -EOPNOTSUPP,
			       "qcow2 incompatible feature bits 0x%llx",
			       (unsigned long long)(incompat & ~QC_INCOMPAT_KNOWN));
		goto fail;
	}
	if (incompat & QC_INCOMPAT_CORRUPT) {
		ret = img_fail(o, -EOPNOTSUPP,
			       "qcow2 marked corrupt by QEMU (qemu-img check)");
		goto fail;
	}
	if (incompat & QC_INCOMPAT_DATA_FILE) {
		ret = img_fail(o, -EOPNOTSUPP, "qcow2 with an external data file");
		goto fail;
	}
	info->dirty = incompat & QC_INCOMPAT_DIRTY;
	q->ctype = QC_DEFLATE;
	if (hlen > 104 && h[104]) {
		if (!(incompat & QC_INCOMPAT_COMPRESS) || h[104] != 1)
			goto bad_hdr;
		q->ctype = QC_ZSTD;
	} else if (incompat & QC_INCOMPAT_COMPRESS) {
		goto bad_hdr;
	}
	q->ext_l2 = incompat & QC_INCOMPAT_EXTL2;
	if (q->ext_l2 && q->cbits < 14)
		goto bad_hdr;
	q->esize = q->ext_l2 ? 16 : 8;
	q->l2_entries = q->csize / q->esize;
	q->sub = q->csize / 32;
	if (!q->vsize || q->vsize % 512) {
		ret = img_fail(o, -REFS_EFSCORRUPTED,
			       "qcow2: virtual size %llu",
			       (unsigned long long)q->vsize);
		goto fail;
	}
	need = ((q->vsize - 1) >> q->cbits) / q->l2_entries + 1;
	l1_bytes = (u64)q->l1_size * 8;
	if (q->l1_size < need || l1_bytes > QC_MAX_L1_BYTES ||
	    l1_off & (q->csize - 1) || l1_off > im->fsize ||
	    l1_bytes > im->fsize - l1_off)
		goto bad_hdr;
	q->l1 = malloc(l1_bytes ? l1_bytes : 8);
	q->cin_size = 2 * q->csize;
	q->cin = malloc(q->cin_size);
	im->csize = q->csize;
	im->cbuf = malloc(q->csize);
	c = malloc(q->csize);
	if (!q->l1 || !q->cin || !im->cbuf || !c) {
		ret = -ENOMEM;
		goto fail;
	}
	ret = img_fread(im, l1_off, q->l1, l1_bytes);
	if (ret)
		goto fail;
	for (i = 0; i < q->l1_size; i++)
		q->l1[i] = img_be64((u8 *)&q->l1[i]);
	ret = img_fread(im, 0, c, q->csize);
	if (ret)
		goto fail;
	ret = read_exts(o, c, hlen, q->csize, bfmt, sizeof(bfmt));
	if (ret)
		goto fail;
	ret = codec_init(o, q);
	if (ret)
		goto fail;
	ret = open_backing(im, o, c, bfmt);
	if (ret)
		goto fail;
	free(c);
	info->vsize = q->vsize;
	info->block = q->csize;
	info->extended_l2 = q->ext_l2;
	info->compress = q->ctype == QC_ZSTD ? "zstd" : "deflate";
	im->dev.size = q->vsize;
	*out = &im->dev;
	return 0;

bad_hdr:
	ret = img_fail(o, -REFS_EFSCORRUPTED, "damaged qcow2 header");
fail:
	free(c);
	img_destroy(im);
	return ret;
}
