// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_compress.c - reading compressed containers (spec 013 T001 to T003,
 * T006). A compressed container's clusters have no disk address: a
 * cluster's dense index in the container's allocation bitmap gives its
 * byte offset in the uncompressed data, the compression headers give the
 * unit holding it and that unit's stored bytes in the compressed stream,
 * and the stream is the container's compacted ranges read in order
 * (F-FEAT-035, F-FEAT-037, F-CONT-016). Units are raw, LZ4 blocks or ZSTD
 * frames (F-FEAT-036, F-FEAT-048), decoded by the environment's codecs
 * (refs_decompress()); every unit is checked by length and CRC-32C.
 *
 * The state of a container (bitmap, headers, real starts of its ranges)
 * is loaded and checked on first use and kept with the volume; so is a
 * failure, so a refused container is refused again without reloading. A
 * few decoded units are kept (LRU), so reading a unit's clusters decodes
 * it once. Callers hold the volume lock, as for every core call.
 */
#include "refs_btree.h"
#include "refs_compress.h"
#include "refs_crc.h"
#include "refs_le.h"
#include "refs_util.h"
#include "refs_volume.h"

/**
 * struct cz_hdr - one compression header (F-FEAT-035, type 7)
 * @ustart: start of the uncompressed (dense) bytes it covers
 * @ulen: their length
 * @sstart: start of its stored bytes in the compressed stream
 * @nunits: units
 * @ends: per unit the end offset of its stored bytes (u32 LE each)
 * @csums: per unit its checksum (@dsize bytes LE each), or NULL
 * @dsize: bytes per checksum: 4 (CRC-32C), 8 (CRC-64) or 0 (none)
 * @val: the copied row value @ends and @csums point into
 */
struct cz_hdr {
	u64 ustart;
	u64 ulen;
	u64 sstart;
	u32 nunits;
	const u8 *ends;
	const u8 *csums;
	u32 dsize;
	u8 *val;
};

/**
 * struct cz_cont - the loaded state of one compressed container
 * @ci: its index in the container map
 * @err: the load result, kept
 * @bits: bits in the bitmap (clusters of the container)
 * @words: @bits in 64-bit words
 * @bm: the bitmap, padded to whole words
 * @rank: set bits before each word
 * @dense: set bits in all
 * @nhdr: headers
 * @h: the headers, in index order
 * @real: the real LCN of each compacted range
 */
struct cz_cont {
	u32 ci;
	int err;
	u64 bits;
	u32 words;
	u8 *bm;
	u32 *rank;
	u64 dense;
	u32 nhdr;
	struct cz_hdr *h;
	u64 real[REFS_CONT_MAX_RANGES];
};

/**
 * struct cz_slot - one decoded unit
 * @c: its container (index in refs_cz.c), or -1 when empty
 * @hdr: header index
 * @unit: unit index in the header
 * @len: its uncompressed length
 * @stamp: last use
 * @cap: room in @buf
 * @buf: the decoded bytes
 */
struct cz_slot {
	int c;
	u32 hdr;
	u32 unit;
	u32 len;
	u64 stamp;
	u32 cap;
	u8 *buf;
};

/**
 * struct refs_cz - compression state of a volume
 * @n: loaded containers
 * @max: room in @c
 * @c: the loaded containers
 * @slot: decoded units
 * @clock: use counter for the LRU
 * @scap: room in @sbuf
 * @sbuf: stored bytes of a compressed unit before decoding
 * @codec: the environment's codec context (refs_decompress())
 */
struct refs_cz {
	u32 n;
	u32 max;
	struct cz_cont *c;
	struct cz_slot slot[REFS_CZ_SLOTS];
	u64 clock;
	u32 scap;
	u8 *sbuf;
	void *codec;
};

static int cz_bad(const struct refs_volume *vol, u32 ci, const char *what)
{
	refs_err_ratelimited("compressed container %llu: %s",
			     (unsigned long long)vol->cmap.e[ci].id, what);
	return -REFS_EFSCORRUPTED;
}

static int cz_unsup(const struct refs_volume *vol, u32 ci, const char *what)
{
	refs_err_ratelimited("compressed container %llu: %s; not supported",
			     (unsigned long long)vol->cmap.e[ci].id, what);
	return -EOPNOTSUPP;
}

static u32 pop64(u64 x)
{
	x -= (x >> 1) & 0x5555555555555555ULL;
	x = (x & 0x3333333333333333ULL) + ((x >> 2) & 0x3333333333333333ULL);
	x = (x + (x >> 4)) & 0x0F0F0F0F0F0F0F0FULL;
	return (x * 0x0101010101010101ULL) >> 56;
}

static const struct refs_czrow *zrow(const struct refs_volume *vol, u32 ci)
{
	return &vol->cmap.cz[vol->cmap.e[ci].cz];
}

/* Digest bytes per unit of a checksum type; 0 for none (F-FEAT-053) */
static u32 csum_size(u16 type)
{
	return type == REFS_CZ_CSUM_CRC32C ? 4 :
	       type == REFS_CZ_CSUM_CRC64 ? 8 : 0;
}

/*
 * The row's fields against what the facts verify (F-FEAT-034, F-FEAT-036,
 * F-FEAT-052, F-FEAT-053): volumes 3.8, 3.10 and from 3.12 (3.9 and 3.11
 * behind their switch), formats 1 and 2 (3 behind its switch), unit checksum type
 * 0 (none, below 3.13), 1 (CRC-32C) or 2 (CRC-64), a unit size that is
 * a power of two of whole clusters, and one or two compacted ranges (three
 * and four behind the multi-range switch).
 */
static int check_row(const struct refs_volume *vol, u32 ci)
{
	const struct refs_czrow *z = zrow(vol, ci);
	u32 cs = vol->vbr.cluster_size;

	if (vol->vbr.minor < 8)
		return cz_unsup(vol, ci, "compression below ReFS 3.8");
	/* 3.8, 3.10 and 3.12 on are verified (F-FEAT-052) */
	if ((vol->vbr.minor == 9 || vol->vbr.minor == 11) &&
	    !(vol->cz_allow & REFS_CZ_ALLOW_V39))
		return cz_unsup(vol, ci, "compression on ReFS 3.9 and 3.11");
	if (z->format == REFS_CZ_FORMAT_LZ4_HW &&
	    !(vol->cz_allow & REFS_CZ_ALLOW_FORMAT3))
		return cz_unsup(vol, ci, "compression format 3 (LZ4 with QAT)");
	if (z->format != REFS_CZ_FORMAT_LZ4 &&
	    z->format != REFS_CZ_FORMAT_ZSTD &&
	    z->format != REFS_CZ_FORMAT_LZ4_HW) {
		refs_err_ratelimited("compressed container %llu: compression format %u; not supported",
				     (unsigned long long)vol->cmap.e[ci].id,
				     z->format);
		return -EOPNOTSUPP;
	}
	if (z->csum == REFS_CZ_CSUM_CRC64 &&
	    !(vol->cz_allow & REFS_CZ_ALLOW_CSUM64))
		return cz_unsup(vol, ci, "unit checksum type 2 (CRC-64)");
	if (z->csum != REFS_CZ_CSUM_NONE && z->csum != REFS_CZ_CSUM_CRC32C &&
	    z->csum != REFS_CZ_CSUM_CRC64) {
		refs_err_ratelimited("compressed container %llu: unit checksum type %u; not supported",
				     (unsigned long long)vol->cmap.e[ci].id,
				     z->csum);
		return -EOPNOTSUPP;
	}
	if (z->unit < cs || z->unit > REFS_CZ_MAX_UNIT ||
	    (z->unit & (z->unit - 1)) || !z->uph)
		return cz_bad(vol, ci, "unit size or units per header");
	/* one and two ranges are verified (F-CONT-013, EXP-097) */
	if (z->nranges > 2 && !(vol->cz_allow & REFS_CZ_ALLOW_MULTIRANGE))
		return cz_unsup(vol, ci, "compacted into more than two ranges");
	return 0;
}

struct load_ctx {
	const struct refs_volume *vol;
	struct cz_cont *c;
	u64 id;
	u32 maxhdr;
	int err;
};

static int load_bitmap(struct load_ctx *l, const struct refs_row *row)
{
	const struct refs_volume *vol = l->vol;
	struct cz_cont *c = l->c;
	u64 n = vol->cmap.n, bytes = (n + 7) / 8;

	if (c->bm)
		return cz_bad(vol, c->ci, "two bitmaps");
	if (row->val_len < REFS_CZ_BM_DATA_OFF ||
	    row->val[REFS_CZ_BM_ONE_OFF] != 1 ||
	    row->val[REFS_CZ_BM_DATA_OFF_OFF] != REFS_CZ_BM_DATA_OFF ||
	    refs_le64(row->val + REFS_CZ_BM_FIRST_OFF) != l->id * 2 * n ||
	    refs_le64(row->val + REFS_CZ_BM_BITS_OFF) != n ||
	    !refs_in_bounds(row->val_len, REFS_CZ_BM_DATA_OFF, bytes))
		return cz_bad(vol, c->ci, "allocation bitmap");
	c->bits = n;
	c->words = (n + 63) / 64;
	c->bm = refs_zalloc((size_t)c->words * 8);
	if (!c->bm)
		return -ENOMEM;
	memcpy(c->bm, row->val + REFS_CZ_BM_DATA_OFF, bytes);
	return 0;
}

static int load_header(struct load_ctx *l, const struct refs_row *row,
		       u32 idx)
{
	const struct refs_volume *vol = l->vol;
	struct cz_cont *c = l->c;
	struct cz_hdr *h;
	u16 type = zrow(vol, c->ci)->csum;
	u32 flags, units, need, dsize = csum_size(type);

	if (idx >= l->maxhdr)
		return cz_bad(vol, c->ci, "header index");
	h = &c->h[idx];
	if (h->val)
		return cz_bad(vol, c->ci, "two headers with one index");
	if (row->val_len < REFS_CZ_HDR_SIZE ||
	    refs_le32(row->val + REFS_CZ_HDR_SIZE_OFF) != REFS_CZ_HDR_SIZE)
		return cz_bad(vol, c->ci, "header size");
	flags = refs_le32(row->val + REFS_CZ_HDR_FLAGS_OFF);
	units = refs_le32(row->val + REFS_CZ_HDR_UNITS_OFF);
	if (flags & ~(REFS_CZ_HDR_F_SHORT | REFS_CZ_HDR_F_CSUMS))
		return cz_unsup(vol, c->ci, "header flags");
	/* the row's checksum type rules (F-FEAT-052): flag 0x2 and +0x3C */
	if (!!(flags & REFS_CZ_HDR_F_CSUMS) != !!dsize ||
	    refs_le16(row->val + REFS_CZ_HDR_CSUM_OFF) != type)
		return cz_bad(vol, c->ci, "header checksum type");
	if (!units || units > zrow(vol, c->ci)->uph)
		return cz_bad(vol, c->ci, "units in a header");
	need = REFS_CZ_HDR_SIZE + units * (4 + dsize);
	if (row->val_len < need)
		return cz_bad(vol, c->ci, "header value too short");
	h->val = refs_zalloc(need);
	if (!h->val)
		return -ENOMEM;
	memcpy(h->val, row->val, need);
	h->ustart = refs_le64(h->val + REFS_CZ_HDR_USTART_OFF);
	h->ulen = refs_le64(h->val + REFS_CZ_HDR_ULEN_OFF);
	h->sstart = refs_le64(h->val + REFS_CZ_HDR_SSTART_OFF);
	h->nunits = units;
	h->ends = h->val + REFS_CZ_HDR_SIZE;
	h->csums = dsize ? h->ends + units * 4 : NULL;
	h->dsize = dsize;
	/* the short flag is checked with the lengths in check_headers() */
	if (refs_le64(h->val + REFS_CZ_HDR_SLEN_OFF) > U32_MAX)
		return cz_bad(vol, c->ci, "header stream length");
	return 0;
}

static int load_row(void *ctx, const struct refs_row *row)
{
	struct load_ctx *l = ctx;
	u32 idx, type;

	if (row->key_len != REFS_CZ_KEY_LEN)
		return cz_bad(l->vol, l->c->ci, "root 10 key length");
	if (refs_le64(row->key) != l->id)
		return 0;
	if (row->val_len < REFS_CZ_KEY_LEN ||
	    memcmp(row->val, row->key, REFS_CZ_KEY_LEN))
		return cz_bad(l->vol, l->c->ci, "root 10 row value");
	idx = refs_le32(row->key + REFS_CZ_KEY_INDEX_OFF);
	type = refs_le32(row->key + REFS_CZ_KEY_TYPE_OFF);
	switch (type) {
	case REFS_CZ_ROW_BITMAP:
		if (idx)
			return cz_bad(l->vol, l->c->ci, "bitmap index");
		return load_bitmap(l, row);
	case REFS_CZ_ROW_HEADER:
		return load_header(l, row, idx);
	default:
		/* type 5 (the current bitmap) and others: not for reading */
		return 0;
	}
}

/*
 * The headers in index order (F-FEAT-035): each starts where the previous
 * one ends in both coordinates, the first at 0 uncompressed; every header
 * but the last has the row's units per header, all of full unit size; the
 * last may end with a short unit (flag 0x1). Unit end offsets increase,
 * each unit's stored length is 1 to its uncompressed length, and the
 * last end is the header's stream end.
 */
static int check_headers(const struct refs_volume *vol, struct cz_cont *c,
			 u64 *ubytes, u64 *sbytes)
{
	const struct refs_czrow *z = zrow(vol, c->ci);
	u64 u = 0, s = 0;
	u32 i, k;

	for (i = 0; i < c->nhdr; i++) {
		struct cz_hdr *h = &c->h[i];
		u64 full = (u64)h->nunits * z->unit, prev, slen;
		bool last = i == c->nhdr - 1;
		u32 flags;

		if (!h->val)
			return cz_bad(vol, c->ci, "a header is missing");
		flags = refs_le32(h->val + REFS_CZ_HDR_FLAGS_OFF);
		slen = refs_le64(h->val + REFS_CZ_HDR_SLEN_OFF);
		if (h->ustart != u || (i && h->sstart != s))
			return cz_bad(vol, c->ci, "headers not contiguous");
		if (!last && (h->nunits != z->uph || h->ulen != full ||
			      (flags & REFS_CZ_HDR_F_SHORT)))
			return cz_bad(vol, c->ci, "header length");
		if (last && ((flags & REFS_CZ_HDR_F_SHORT) ?
			     h->ulen <= full - z->unit || h->ulen >= full :
			     h->ulen != full))
			return cz_bad(vol, c->ci, "last header length");
		if (h->ulen % vol->vbr.cluster_size)
			return cz_bad(vol, c->ci, "header length in clusters");
		prev = h->sstart;
		for (k = 0; k < h->nunits; k++) {
			u64 end = refs_le32(h->ends + 4 * k);
			u64 ulen = k == h->nunits - 1 ?
				   h->ulen - (u64)k * z->unit : z->unit;

			if (end <= prev || end - prev > ulen)
				return cz_bad(vol, c->ci, "unit stored length");
			prev = end;
		}
		if (prev != h->sstart + slen)
			return cz_bad(vol, c->ci, "header stream length");
		u = h->ustart + h->ulen;
		s = prev;
	}
	*ubytes = u;
	*sbytes = s;
	return 0;
}

/*
 * Each compacted range lies inside one plain target container
 * (F-FEAT-037 step 5, F-CONT-016 step 6): its first and last cluster
 * translate, contiguously; a compressed or compacted target is refused
 */
static int map_ranges(struct refs_volume *vol, struct cz_cont *c, u64 *clusters)
{
	const struct refs_czrow *z = zrow(vol, c->ci);
	u64 total = 0, last;
	u32 r;
	int ret;

	for (r = 0; r < z->nranges; r++) {
		ret = refs_vlcn_to_lcn(&vol->cmap, z->rstart[r], &c->real[r]);
		if (!ret)
			ret = refs_vlcn_to_lcn(&vol->cmap,
					       z->rstart[r] + z->rlen[r] - 1,
					       &last);
		if (ret)
			return ret;
		if (last - c->real[r] != z->rlen[r] - 1)
			return cz_bad(vol, c->ci, "compacted range not contiguous");
		total += z->rlen[r];
	}
	*clusters = total;
	return 0;
}

static void cont_free(struct cz_cont *c)
{
	u32 i;

	for (i = 0; c->h && i < c->nhdr; i++)
		refs_free(c->h[i].val);
	refs_free(c->h);
	refs_free(c->bm);
	refs_free(c->rank);
	c->h = NULL;
	c->bm = NULL;
	c->rank = NULL;
}

static int cont_load(struct refs_volume *vol, struct cz_cont *c)
{
	const struct refs_global_root *g =
		&refs_global_roots[REFS_ROOT_COMPRESSION];
	const struct refs_czrow *z = zrow(vol, c->ci);
	struct refs_tree t = { .pc = &vol->pc, .cmap = &vol->cmap,
			       .root = &vol->ck.roots[REFS_ROOT_COMPRESSION],
			       .table_id = g->table_id };
	struct load_ctx l = { .vol = vol, .c = c, .id = vol->cmap.e[c->ci].id };
	struct refs_tree_info info;
	u64 cs = vol->vbr.cluster_size, per, ubytes, sbytes, clusters;
	u32 i;
	int ret;

	ret = check_row(vol, c->ci);
	if (ret)
		return ret;
	ret = map_ranges(vol, c, &clusters);
	if (ret)
		return ret;
	/* at most the container's bytes, in headers of uph units */
	per = (u64)z->uph * z->unit;
	l.maxhdr = (vol->cmap.n * cs + per - 1) / per;
	c->h = refs_zalloc((size_t)l.maxhdr * sizeof(*c->h));
	if (!c->h)
		return -ENOMEM;
	c->nhdr = l.maxhdr;
	ret = refs_tree_iter(&t, load_row, &l, &info);
	if (ret)
		return ret;
	if (info.schema != REFS_SCHEMA_CZINDEX)
		return cz_bad(vol, c->ci, "root 10 schema");
	if (!c->bm)
		return cz_bad(vol, c->ci, "no allocation bitmap");
	/* the headers present are 0 to k - 1 (checked in check_headers()) */
	while (c->nhdr && !c->h[c->nhdr - 1].val)
		c->nhdr--;
	if (!c->nhdr)
		return cz_bad(vol, c->ci, "no compression headers");
	ret = check_headers(vol, c, &ubytes, &sbytes);
	if (ret)
		return ret;
	if (sbytes > clusters * cs)
		return cz_bad(vol, c->ci, "stream beyond the compacted ranges");
	c->rank = refs_zalloc((size_t)c->words * sizeof(*c->rank));
	if (!c->rank)
		return -ENOMEM;
	for (i = 0; i < c->words; i++) {
		c->rank[i] = c->dense;
		c->dense += pop64(refs_le64(c->bm + 8 * i));
	}
	/* bits past the container's clusters must be clear */
	if (c->bits % 64 &&
	    refs_le64(c->bm + 8 * (c->words - 1)) >> (c->bits % 64))
		return cz_bad(vol, c->ci, "allocation bitmap");
	if (c->dense * cs > ubytes)
		return cz_bad(vol, c->ci, "more clusters than compressed data");
	return 0;
}

static struct refs_cz *cz_get(struct refs_volume *vol)
{
	u32 i;

	if (!vol->cz) {
		vol->cz = refs_zalloc(sizeof(*vol->cz));
		if (vol->cz)
			for (i = 0; i < REFS_CZ_SLOTS; i++)
				vol->cz->slot[i].c = -1;
	}
	return vol->cz;
}

/* The loaded state of container @ci, loading it on first use */
static int cont_get(struct refs_volume *vol, u32 ci, struct cz_cont **out)
{
	struct refs_cz *z = cz_get(vol);
	struct cz_cont *c;
	u32 i;
	int ret;

	if (!z)
		return -ENOMEM;
	for (i = 0; i < z->n; i++) {
		if (z->c[i].ci == ci) {
			*out = &z->c[i];
			return z->c[i].err;
		}
	}
	if (z->n == z->max) {
		u32 max = z->max ? 2 * z->max : 4;
		struct cz_cont *nc = refs_zalloc((size_t)max * sizeof(*nc));

		if (!nc)
			return -ENOMEM;
		if (z->n)
			memcpy(nc, z->c, z->n * sizeof(*nc));
		refs_free(z->c);
		z->c = nc;
		z->max = max;
	}
	c = &z->c[z->n];
	memset(c, 0, sizeof(*c));
	c->ci = ci;
	c->err = cont_load(vol, c);
	if (c->err && c->err != -REFS_EFSCORRUPTED &&
	    c->err != -REFS_EFSBADCRC && c->err != -EOPNOTSUPP) {
		/*
		 * not kept: no memory or an I/O error may be gone at the next
		 * call; damage and unsupported forms stay refused
		 */
		ret = c->err;
		cont_free(c);
		return ret;
	}
	if (c->err)
		cont_free(c);
	z->n++;
	*out = c;
	return c->err;
}

/**
 * refs_cz_unverified() - the value of an option that turns on a compressed
 *	form on driver facts only (constitution Principle V, 1.0.3)
 * @name: the value
 * @bits: the matching REFS_CZ_ALLOW_* bit would be added here
 *
 * No form can be turned on this way at present: CRC-64 units, the first
 * (unverified=crc64, owner 2026-11-23), are verified since EXP-101 and
 * read by default; the option was removed with that (owner).
 *
 * Return: -EINVAL.
 */
int refs_cz_unverified(const char *name, unsigned int *bits)
{
	return -EINVAL;
}

/**
 * refs_cz_check() - load and check a compressed container's state
 * @vol: the volume
 * @ci: the container's index in @vol->cmap (from refs_vlcn_map())
 *
 * Used when a file is opened, so a container that cannot be read refuses
 * the file at open (spec 013 FR-001, Story 2).
 *
 * Return: 0, -EOPNOTSUPP for a form the facts do not verify, -ENOMEM, or
 * another negative errno for damage.
 */
int refs_cz_check(struct refs_volume *vol, u32 ci)
{
	struct cz_cont *c;

	return cont_get(vol, ci, &c);
}

/* @len bytes at byte @pos of the compressed stream (F-FEAT-037 step 5) */
static int read_stream(struct refs_volume *vol, const struct cz_cont *c,
		       u64 pos, u8 *out, u32 len)
{
	const struct refs_czrow *z = zrow(vol, c->ci);
	u64 cs = vol->vbr.cluster_size;
	u32 r;
	int ret;

	for (r = 0; r < z->nranges && len; r++) {
		u64 rbytes = z->rlen[r] * cs, take;

		if (pos >= rbytes) {
			pos -= rbytes;
			continue;
		}
		take = rbytes - pos < len ? rbytes - pos : len;
		ret = refs_dev_read(vol->dev, c->real[r] * cs + pos, out, take);
		if (ret)
			return ret;
		out += take;
		len -= take;
		pos = 0;
	}
	return len ? cz_bad(vol, c->ci, "stream beyond the compacted ranges") :
		     0;
}

static int grow(u8 **buf, u32 *cap, u32 len)
{
	if (*cap >= len)
		return 0;
	refs_free(*buf);
	*cap = 0;
	*buf = refs_zalloc(len);
	if (!*buf)
		return -ENOMEM;
	*cap = len;
	return 0;
}

/*
 * Unit @k of header @hi decoded into a slot (F-FEAT-036, F-FEAT-037 step
 * 4 and 6): its stored bytes, the CRC-32C of those bytes, raw when the
 * stored length is the uncompressed length, else the row's codec with
 * exactly that output length
 */
static int unit_get(struct refs_volume *vol, int cidx, u32 hi, u32 k,
		    struct cz_slot **out)
{
	struct refs_cz *z = vol->cz;
	const struct cz_cont *c = &z->c[cidx];
	const struct cz_hdr *h = &c->h[hi];
	const struct refs_czrow *zr = zrow(vol, c->ci);
	struct cz_slot *sl = NULL;
	u32 s0, s1, slen, ulen, i;
	u8 *src;
	int ret;

	for (i = 0; i < REFS_CZ_SLOTS; i++) {
		struct cz_slot *t = &z->slot[i];

		if (t->c == cidx && t->hdr == hi && t->unit == k) {
			t->stamp = ++z->clock;
			*out = t;
			return 0;
		}
		if (!sl || t->c < 0 || (sl->c >= 0 && t->stamp < sl->stamp))
			sl = t;
	}
	s0 = k ? refs_le32(h->ends + 4 * (k - 1)) : h->sstart;
	s1 = refs_le32(h->ends + 4 * k);
	slen = s1 - s0;
	ulen = k == h->nunits - 1 ? h->ulen - (u64)k * zr->unit : zr->unit;
	sl->c = -1;
	ret = grow(&sl->buf, &sl->cap, zr->unit);
	if (!ret && slen != ulen)
		ret = grow(&z->sbuf, &z->scap, zr->unit);
	if (ret)
		return ret;
	src = slen == ulen ? sl->buf : z->sbuf;
	ret = read_stream(vol, c, s0, src, slen);
	if (ret)
		return ret;
	if (h->csums &&
	    !refs_csum_ok(h->dsize == 4 ?
			  refs_crc32c(src, slen) ==
			  refs_le32(h->csums + 4 * k) :
			  refs_crc64_nvme(src, slen) ==
			  refs_le64(h->csums + 8 * k))) {
		refs_err_ratelimited("compressed container %llu: checksum mismatch in unit %u of header %u",
				     (unsigned long long)vol->cmap.e[c->ci].id,
				     k, hi);
		return -EIO;
	}
	if (slen != ulen) {
		u16 fmt = zr->format == REFS_CZ_FORMAT_LZ4_HW ?
			  REFS_CZ_FORMAT_LZ4 : zr->format;

		ret = refs_decompress(&z->codec, fmt, src, slen, sl->buf, ulen);
		if (ret == -EOPNOTSUPP || ret == -ENOMEM)
			return ret;
		if (ret) {
			refs_err_ratelimited("compressed container %llu: unit %u of header %u does not decode to %u bytes",
					     (unsigned long long)vol->cmap.e[c->ci].id,
					     k, hi, ulen);
			return -EIO;
		}
	}
	sl->c = cidx;
	sl->hdr = hi;
	sl->unit = k;
	sl->len = ulen;
	sl->stamp = ++z->clock;
	*out = sl;
	return 0;
}

/**
 * refs_cz_read() - read bytes of a compressed container
 * @vol: the volume
 * @ci: the container's index in @vol->cmap (from refs_vlcn_map())
 * @off: the first cluster's offset in the container
 * @skip: the first byte within that cluster
 * @out: destination
 * @len: bytes wanted; the caller keeps them inside the container
 *
 * Per cluster (F-FEAT-037): its bit must be set, its dense index gives
 * the byte offset in the uncompressed data, which gives the header, the
 * unit and the place in the decoded unit.
 *
 * Return: 0, -EOPNOTSUPP, -ENOMEM, -EIO (a unit's checksum or decoding
 * failed) or -REFS_EFSCORRUPTED.
 */
int refs_cz_read(struct refs_volume *vol, u32 ci, u64 off, u32 skip,
		 u8 *out, u64 len)
{
	u64 cs = vol->vbr.cluster_size, pos = off * cs + skip;
	const struct refs_czrow *zr;
	struct cz_cont *c;
	int ret, cidx;

	ret = cont_get(vol, ci, &c);
	if (ret)
		return ret;
	cidx = c - vol->cz->c;
	zr = zrow(vol, ci);
	while (len) {
		u64 k = pos / cs, in = pos % cs, d, b, per, take;
		const struct cz_hdr *h;
		struct cz_slot *sl;
		u32 hi, u;
		u64 w;

		if (k >= c->bits)
			return cz_bad(vol, ci, "read beyond the container");
		w = refs_le64(c->bm + 8 * (k / 64));
		if (!(w >> (k % 64) & 1))
			return cz_bad(vol, ci, "cluster holds no data");
		d = c->rank[k / 64] + pop64(w & ((1ULL << (k % 64)) - 1));
		b = d * cs + in;
		per = (u64)zr->uph * zr->unit;
		hi = b / per;
		if (hi >= c->nhdr)
			return cz_bad(vol, ci, "cluster beyond the headers");
		h = &c->h[hi];
		u = (b - h->ustart) / zr->unit;
		if (b < h->ustart || b >= h->ustart + h->ulen || u >= h->nunits)
			return cz_bad(vol, ci, "cluster beyond its header");
		/* a refused container is not reloaded: c stays valid */
		ret = unit_get(vol, cidx, hi, u, &sl);
		if (ret)
			return ret;
		b -= h->ustart + (u64)u * zr->unit;
		take = cs - in;
		if (take > len)
			take = len;
		if (b + take > sl->len)
			return cz_bad(vol, ci, "cluster beyond its unit");
		memcpy(out, sl->buf + b, take);
		out += take;
		pos += take;
		len -= take;
	}
	return 0;
}

/**
 * refs_cz_free() - free a volume's compression state
 * @vol: the volume
 */
void refs_cz_free(struct refs_volume *vol)
{
	struct refs_cz *z = vol->cz;
	u32 i;

	if (!z)
		return;
	for (i = 0; i < z->n; i++)
		cont_free(&z->c[i]);
	for (i = 0; i < REFS_CZ_SLOTS; i++)
		refs_free(z->slot[i].buf);
	refs_free(z->sbuf);
	refs_free(z->c);
	refs_decompress_free(z->codec);
	refs_free(z);
	vol->cz = NULL;
}
