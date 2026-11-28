// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_vhdx.c - VHDX images (spec 021 FR-002), from Microsoft's public
 * [MS-VHDX] "Virtual Hard Disk v2 (VHDX) File Format": the two headers,
 * the log (replayed into memory, never into the file), the region table,
 * the metadata items, the BAT with its sector bitmap blocks, and the VHDX
 * parent locator of a differencing disk.
 *
 * Reads follow the document's block states: fully present from the file;
 * zero and unmapped as zeros; not present as zeros, or from the parent in
 * a differencing disk; partially present per sector through the sector
 * bitmap. Undefined is read as zeros in a fixed or dynamic disk (one of
 * the document's allowed behaviours) and fails with -EIO in a
 * differencing disk, where neither zeros nor the parent are certain.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "refs_crc.h"
#include "refs_img_int.h"
#include "refs_le.h"

#define KIB			1024ULL
#define MIB			(1024 * KIB)
#define VX_HDR1			(64 * KIB)
#define VX_HDR2			(128 * KIB)
#define VX_HDR_LEN		(4 * KIB)
#define VX_RT1			(192 * KIB)
#define VX_RT2			(256 * KIB)
#define VX_RT_LEN		(64 * KIB)
#define VX_RT_MAX		2047
#define VX_MD_TABLE		(64 * KIB)
#define VX_MD_MAX		2047
#define VX_MAX_VSIZE		(64ULL << 40)
#define VX_SECTOR		4096
#define VX_MAX_OVERLAY		262144	/* replayed 4 KiB sectors held */

/* payload block states */
#define PB_NOT_PRESENT		0
#define PB_UNDEFINED		1
#define PB_ZERO			2
#define PB_UNMAPPED		3
#define PB_FULLY_PRESENT	6
#define PB_PARTIALLY_PRESENT	7
#define SB_PRESENT		6
#define BAT_RESERVED		0x00000000000FFFF8ULL	/* bits 3-19 */

static const char GUID_BAT[] = "2dc27766-f623-4200-9d64-115e9bfd4a08";
static const char GUID_METADATA[] = "8b7ca206-4790-4b9a-b8fe-575f050f886e";
static const char GUID_FILE_PARAMS[] = "caa16737-fa36-4d43-b3b6-33f0aa44e76b";
static const char GUID_VSIZE[] = "2fa54224-cd1b-4876-b211-5dbed83bf4b8";
static const char GUID_DISK_ID[] = "beca12ab-b2e6-4523-93ef-c309e000c746";
static const char GUID_LSS[] = "8141bf1d-a96f-4709-ba47-f233a8faab5f";
static const char GUID_PSS[] = "cda348c7-445d-4471-9cc9-e9885251c556";
static const char GUID_PARENT[] = "a8d35f2d-b30b-454d-abf7-d3d84834ab0c";
static const char GUID_LOC_VHDX[] = "b04aefb7-d19e-4a81-b789-25b8e9445913";

struct vhdx {
	u64 vsize;
	u32 block;
	u32 lss;
	u32 pss;
	bool diff;
	u64 chunk_ratio;
	u64 bat_off;
	u64 bat_entries;
};

static bool guid_is(const u8 *g, const char *text)
{
	char t[37];

	img_guid_text(g, t);
	return !strcmp(t, text);
}

static bool all_zero(const u8 *p, size_t n)
{
	while (n--)
		if (*p++)
			return false;
	return true;
}

static int bat_entry(struct img *im, u64 idx, u64 *ent)
{
	struct vhdx *x = im->fmt;
	u8 raw[8];
	int ret;

	if (idx >= x->bat_entries)
		return -EIO;
	ret = img_tc_read(im, x->bat_off + idx * 8, raw, 8);
	if (ret)
		return ret;
	*ent = refs_le64(raw);
	return *ent & BAT_RESERVED ? -EIO : 0;
}

/*
 * A block of @len bytes at the entry's offset, inside the file and after
 * the header section (the first 1 MiB, [MS-VHDX] 2.5.1)
 */
static int block_at(struct img *im, u64 ent, u64 len, u64 *off)
{
	*off = (ent >> 20) * MIB;
	if (*off < MIB || *off > im->fsize || len > im->fsize - *off)
		return -EIO;
	return 0;
}

/* Partially present: the run of sectors with the same bitmap bit */
static int partial(struct img *im, u64 voff, u64 boff, u64 in,
		   struct img_ext *e)
{
	struct vhdx *x = im->fmt;
	u64 per_sb = 1ULL << 23;	/* sectors per sector bitmap block */
	u64 sec = voff / x->lss, last = (voff + e->len - 1) / x->lss, s;
	u64 chunk = sec / per_sb, sbe, sboff, n;
	u32 first = 2, bit;
	u8 bm[64];
	int ret;

	ret = bat_entry(im, chunk * (x->chunk_ratio + 1) + x->chunk_ratio,
			&sbe);
	if (ret)
		return ret;
	if ((sbe & 7) != SB_PRESENT || block_at(im, sbe, MIB, &sboff))
		return -EIO;
	/* a payload block never spans two chunks */
	for (s = sec; s <= last; ) {
		u64 rel = s % per_sb, byte = rel / 8;
		u32 cnt = (u32)img_min((u64)sizeof(bm), (last - s) / 8 + 2);

		if (cnt > MIB - byte)
			cnt = (u32)(MIB - byte);
		ret = img_tc_read(im, sboff + byte, bm, cnt);
		if (ret)
			return ret;
		for (; s <= last && (s % per_sb) / 8 < byte + cnt; s++) {
			bit = bm[(s % per_sb) / 8 - byte] >> (s % 8) & 1;
			if (first == 2) {
				first = bit;
			} else if (bit != first) {
				n = s * x->lss - voff;
				e->len = img_min(e->len, n);
				goto done;
			}
		}
	}
done:
	if (first) {
		e->kind = IMG_DATA;
		e->foff = boff + in;
	} else {
		e->kind = IMG_PARENT;
	}
	return 0;
}

static int vx_map(struct img *im, u64 voff, u64 maxlen, struct img_ext *e)
{
	struct vhdx *x = im->fmt;
	u64 blk = voff / x->block, in = voff % x->block, ent, boff;
	int ret;

	e->len = img_min(maxlen, x->block - in);
	ret = bat_entry(im, blk + blk / x->chunk_ratio, &ent);
	if (ret)
		return ret;
	switch (ent & 7) {
	case PB_FULLY_PRESENT:
		if (block_at(im, ent, x->block, &boff))
			return -EIO;
		e->kind = IMG_DATA;
		e->foff = boff + in;
		return 0;
	case PB_ZERO:
	case PB_UNMAPPED:
		e->kind = IMG_ZERO;
		return 0;
	case PB_NOT_PRESENT:
		e->kind = x->diff ? IMG_PARENT : IMG_ZERO;
		return 0;
	case PB_UNDEFINED:
		if (x->diff)
			return -EIO;
		e->kind = IMG_ZERO;
		return 0;
	case PB_PARTIALLY_PRESENT:
		if (!x->diff || block_at(im, ent, x->block, &boff))
			return -EIO;
		return partial(im, voff, boff, in, e);
	}
	return -EIO;
}

static void vx_release(struct img *im)
{
	free(im->fmt);
}

static const struct img_ops vx_ops = {
	.map = vx_map,
	.release = vx_release,
};

/* ---- headers ---- */

static bool header_ok(const u8 *h)
{
	u8 c[VX_HDR_LEN];

	if (memcmp(h, "head", 4))
		return false;
	memcpy(c, h, sizeof(c));
	memset(c + 4, 0, 4);
	return refs_crc32c(c, sizeof(c)) == refs_le32(h + 4);
}

static int read_header(struct img *im, struct img_open *o, u8 *cur)
{
	u8 h1[VX_HDR_LEN], h2[VX_HDR_LEN];
	bool ok1, ok2;

	ok1 = !img_fread(im, VX_HDR1, h1, sizeof(h1)) && header_ok(h1);
	ok2 = !img_fread(im, VX_HDR2, h2, sizeof(h2)) && header_ok(h2);
	if (!ok1 && !ok2)
		return img_fail(o, -REFS_EFSCORRUPTED,
				"VHDX: no valid header");
	if (ok1 && ok2 && refs_le64(h1 + 8) == refs_le64(h2 + 8))
		return img_fail(o, -REFS_EFSCORRUPTED,
				"VHDX: both headers have the same sequence number");
	memcpy(cur, ok1 && (!ok2 || refs_le64(h1 + 8) > refs_le64(h2 + 8)) ?
	       h1 : h2, VX_HDR_LEN);
	if (refs_le16(cur + 66) != 1)
		return img_fail(o, -EOPNOTSUPP, "VHDX version %u",
				refs_le16(cur + 66));
	return 0;
}

/* ---- the log ---- */

struct log {
	u64 off;	/* file offset of the log */
	u64 len;	/* its length */
	const u8 *guid;	/* LogGuid of the header */
	u64 budget;	/* entry bytes the scan may still read (a hostile log
			 * of plausible headers must not cost len^2)
			 */
};

/* One 4 KiB sector of the ring at @pos (a multiple of 4096 below len) */
static int log_sector(struct img *im, const struct log *l, u64 pos, u8 *buf)
{
	/* the file itself, never the replayed overlay (inside the real file:
	 * checked when the log is found)
	 */
	return refs_dev_read(im->file, l->off + pos % l->len, buf, VX_SECTOR);
}

static u64 desc_sectors(u32 count)
{
	return count <= 126 ? 1 : 1 + ((u64)count - 126 + 127) / 128;
}

/* A descriptor, 32 bytes, of an entry read into @ent */
static const u8 *descriptor(const u8 *ent, u32 i)
{
	if (i < 126)
		return ent + 64 + 32 * i;
	i -= 126;
	return ent + VX_SECTOR * (1 + i / 128) + 32 * (i % 128);
}

/*
 * The entry at @pos, read whole into a new buffer and checked (signature,
 * lengths, log GUID, checksum, every descriptor and data sector); NULL if
 * it is not a valid entry.
 */
static u8 *log_entry(struct img *im, struct log *l, u64 pos,
		     u64 *seq, u32 *elen, u32 *tail)
{
	u8 s[VX_SECTOR], *ent;
	u32 len, count, ndata = 0, i, crc;
	u64 sq, nd;

	if (log_sector(im, l, pos, s) || memcmp(s, "loge", 4))
		return NULL;
	len = refs_le32(s + 8);
	*tail = refs_le32(s + 12);
	sq = refs_le64(s + 16);
	count = refs_le32(s + 24);
	if (!len || len % VX_SECTOR || len > l->len || *tail % VX_SECTOR ||
	    *tail >= l->len || !sq || refs_le32(s + 28) ||
	    memcmp(s + 32, l->guid, 16))
		return NULL;
	nd = desc_sectors(count);
	if (nd * VX_SECTOR > len)
		return NULL;
	/* the descriptors in the first sector, before reading the rest */
	for (i = 0; i < count && i < 126; i++) {
		const u8 *d = s + 64 + 32 * i;

		if ((memcmp(d, "zero", 4) && memcmp(d, "desc", 4)) ||
		    refs_le64(d + 24) != sq)
			return NULL;
	}
	if (len > l->budget)
		return NULL;
	l->budget -= len;
	ent = malloc(len);
	if (!ent)
		return NULL;
	for (i = 0; i < len / VX_SECTOR; i++)
		if (log_sector(im, l, pos + (u64)i * VX_SECTOR,
			       ent + (u64)i * VX_SECTOR))
			goto bad;
	crc = refs_le32(ent + 4);
	memset(ent + 4, 0, 4);
	if (refs_crc32c(ent, len) != crc)
		goto bad;
	memcpy(ent + 4, &crc, 4);	/* not used again; keep it tidy */
	for (i = 0; i < count; i++) {
		const u8 *d = descriptor(ent, i);
		u64 foff = refs_le64(d + 16);

		if (refs_le64(d + 24) != sq || foff % VX_SECTOR)
			goto bad;
		if (!memcmp(d, "zero", 4)) {
			u64 zl = refs_le64(d + 8);

			if (refs_le32(d + 4) || !zl || zl % VX_SECTOR)
				goto bad;
		} else if (!memcmp(d, "desc", 4)) {
			const u8 *ds;

			if ((nd + ndata + 1) * VX_SECTOR > len)
				goto bad;
			ds = ent + (nd + ndata) * VX_SECTOR;
			if (memcmp(ds, "data", 4) ||
			    refs_le32(ds + 4) != (u32)(sq >> 32) ||
			    refs_le32(ds + 4092) != (u32)sq)
				goto bad;
			ndata++;
		} else {
			goto bad;
		}
	}
	*seq = sq;
	*elen = len;
	return ent;
bad:
	free(ent);
	return NULL;
}

/* Apply one valid entry to the overlay */
static int apply_entry(struct img *im, const u8 *ent, u64 *maxend)
{
	u32 count = refs_le32(ent + 24), ndata = 0;
	u64 nd = desc_sectors(count);
	u8 sec[VX_SECTOR];
	u32 i;
	int ret;

	for (i = 0; i < count; i++) {
		const u8 *d = descriptor(ent, i);
		u64 foff = refs_le64(d + 16), end;

		if (!memcmp(d, "zero", 4)) {
			u64 zl = refs_le64(d + 8), k;

			if (check_add_overflow(foff, zl, &end) ||
			    zl / VX_SECTOR > VX_MAX_OVERLAY - im->nov)
				return -E2BIG;
			for (k = 0; k < zl; k += VX_SECTOR) {
				ret = img_ov_add(im, foff + k, NULL);
				if (ret)
					return ret;
			}
		} else {
			const u8 *ds = ent + (nd + ndata++) * VX_SECTOR;

			if (im->nov >= VX_MAX_OVERLAY ||
			    check_add_overflow(foff, (u64)VX_SECTOR, &end))
				return -E2BIG;
			memcpy(sec, d + 8, 8);			/* leading */
			memcpy(sec + 8, ds + 8, 4084);
			memcpy(sec + 4092, d + 4, 4);		/* trailing */
			ret = img_ov_add(im, foff, sec);
			if (ret)
				return ret;
		}
		*maxend = img_max(*maxend, end);
	}
	return 0;
}

struct seq {
	u64 head_seq;
	u32 n;		/* entries */
	u64 *pos;	/* their positions in the log */
};

/*
 * Find the active sequence ([MS-VHDX] 2.3.3) and replay it into the
 * overlay. -EOPNOTSUPP-free: every failure is a damaged log.
 */
static int log_apply(struct img *im, struct img_open *o, const u8 *hdr)
{
	struct log l = { refs_le64(hdr + 72), refs_le32(hdr + 68), hdr + 48,
			 0 };
	u64 cur_tail = 0, old_tail = 0, max_entries, maxend = 0, flushed = 0;
	u64 last_file = 0, *pos, *best = NULL;
	u32 best_n = 0, n, elen, tail, i, k;
	u64 best_seq = 0, seq, last_seq, head;
	int ret = 0;

	if (refs_le16(hdr + 64))
		return img_fail(o, -EOPNOTSUPP, "VHDX log version %u",
				refs_le16(hdr + 64));
	if (!l.len || l.len % MIB || l.off % MIB || l.off < MIB ||
	    l.off > im->file->size || l.len > im->file->size - l.off)
		return img_fail(o, -REFS_EFSCORRUPTED,
				"VHDX: log outside the file");
	max_entries = l.len / VX_SECTOR;
	/* every byte of the log a few times over, then the scan gives up */
	l.budget = 8 * l.len + 64 * MIB;
	pos = malloc(max_entries * sizeof(*pos));
	best = malloc(max_entries * sizeof(*best));
	if (!pos || !best) {
		ret = -ENOMEM;
		goto out;
	}
	for (;;) {
		u8 *ent;
		bool valid = false;

		head = cur_tail;
		n = 0;
		last_seq = 0;
		while (n < max_entries) {
			ent = log_entry(im, &l, head, &seq, &elen, &tail);
			if (!ent)
				break;
			free(ent);
			if (n && seq != last_seq + 1)
				break;
			pos[n++] = head;
			last_seq = seq;
			head = (head + elen) % l.len;
			if (head == cur_tail)
				break;		/* went round the whole ring */
		}
		if (n) {
			/* the head entry's tail must be one of the entries */
			ent = log_entry(im, &l, pos[n - 1], &seq, &elen, &tail);
			if (ent) {
				for (i = 0; i < n && !valid; i++)
					valid = pos[i] == tail;
				free(ent);
			}
		}
		if (valid && last_seq > best_seq) {
			best_seq = last_seq;
			best_n = n;
			memcpy(best, pos, n * sizeof(*pos));
		}
		if (!valid)
			cur_tail = (cur_tail + VX_SECTOR) % l.len;
		else
			cur_tail = head % l.len;
		/* wrapped round (or no progress): the whole log is scanned */
		if (cur_tail <= old_tail)
			break;
		old_tail = cur_tail;
	}
	if (!best_n) {
		ret = img_fail(o, -REFS_EFSCORRUPTED, l.budget < l.len ?
			       "VHDX: the log is too damaged to search" :
			       "VHDX: the log holds no valid sequence");
		goto out;
	}
	l.budget = U64_MAX;	/* the replay re-reads the chosen entries */
	/* replay from the head entry's tail to the head */
	{
		u8 *hent = log_entry(im, &l, best[best_n - 1], &seq, &elen,
				     &tail);

		if (!hent) {
			ret = -REFS_EFSCORRUPTED;
			goto out;
		}
		flushed = refs_le64(hent + 48);
		last_file = refs_le64(hent + 56);
		free(hent);
	}
	if (im->file->size < flushed) {
		ret = img_fail(o, -REFS_EFSCORRUPTED,
			       "VHDX: the file is shorter than its log says (truncated)");
		goto out;
	}
	for (k = 0; k < best_n && best[k] != tail; k++)
		;
	for (; k < best_n; k++) {
		u8 *ent = log_entry(im, &l, best[k], &seq, &elen, &tail);

		if (!ent) {
			ret = -REFS_EFSCORRUPTED;
			goto out;
		}
		ret = apply_entry(im, ent, &maxend);
		free(ent);
		if (ret) {
			if (ret == -E2BIG)
				ret = img_fail(o, -EOPNOTSUPP,
					       "VHDX: log too large to replay in memory");
			goto out;
		}
	}
	img_ov_finish(im);
	im->fsize = img_max(im->fsize, img_max(maxend, last_file));
	o->info->log_replayed = true;
out:
	free(pos);
	free(best);
	return ret;
}

/* ---- region table and metadata ---- */

static bool rt_ok(const u8 *rt)
{
	u8 *c;
	bool ok;

	if (memcmp(rt, "regi", 4) || refs_le32(rt + 8) > VX_RT_MAX)
		return false;
	c = malloc(VX_RT_LEN);
	if (!c)
		return false;
	memcpy(c, rt, VX_RT_LEN);
	memset(c + 4, 0, 4);
	ok = refs_crc32c(c, VX_RT_LEN) == refs_le32(rt + 4);
	free(c);
	return ok;
}

static int regions(struct img *im, struct img_open *o, u64 *bat_off,
		   u64 *bat_len, u64 *md_off, u64 *md_len)
{
	u8 *rt = malloc(VX_RT_LEN);
	u32 n, i;
	int ret = 0;

	if (!rt)
		return -ENOMEM;
	*bat_off = *md_off = 0;
	if ((img_fread(im, VX_RT1, rt, VX_RT_LEN) || !rt_ok(rt)) &&
	    (img_fread(im, VX_RT2, rt, VX_RT_LEN) || !rt_ok(rt))) {
		ret = img_fail(o, -REFS_EFSCORRUPTED,
			       "VHDX: no valid region table");
		goto out;
	}
	n = refs_le32(rt + 8);
	for (i = 0; i < n; i++) {
		const u8 *e = rt + 16 + 32 * i;
		u64 off = refs_le64(e + 16), len = refs_le32(e + 24);

		if (off < MIB || off % MIB || len % MIB || off > im->fsize ||
		    len > im->fsize - off) {
			ret = img_fail(o, -REFS_EFSCORRUPTED,
				       "VHDX: region outside the file");
			goto out;
		}
		if (guid_is(e, GUID_BAT)) {
			*bat_off = off;
			*bat_len = len;
		} else if (guid_is(e, GUID_METADATA)) {
			*md_off = off;
			*md_len = len;
		} else if (refs_le32(e + 28) & 1) {
			char g[37];

			img_guid_text(e, g);
			ret = img_fail(o, -EOPNOTSUPP,
				       "VHDX: unknown required region %s", g);
			goto out;
		}
	}
	if (!*bat_off || !*md_off)
		ret = img_fail(o, -REFS_EFSCORRUPTED,
			       "VHDX: BAT or metadata region missing");
out:
	free(rt);
	return ret;
}

/* A metadata item: offset and length checked against the region */
struct item {
	u64 off;	/* file offset */
	u32 len;
	bool found;
};

static int md_items(struct img *im, struct img_open *o, u64 md_off,
		    u64 md_len, struct item *it)
{
	static const char *const known[] = {
		GUID_FILE_PARAMS, GUID_VSIZE, GUID_DISK_ID, GUID_LSS,
		GUID_PSS, GUID_PARENT,
	};
	u8 *t = malloc(VX_MD_TABLE);
	u32 n, i, k;
	bool ok;
	int ret = 0;

	if (!t)
		return -ENOMEM;
	ok = md_len >= VX_MD_TABLE && !img_fread(im, md_off, t, VX_MD_TABLE);
	n = ok ? refs_le16(t + 10) : 0;
	if (!ok || memcmp(t, "metadata", 8) || n > VX_MD_MAX) {
		ret = img_fail(o, -REFS_EFSCORRUPTED,
			       "VHDX: damaged metadata table");
		goto out;
	}
	for (i = 0; i < n; i++) {
		const u8 *e = t + 32 + 32 * i;
		u32 off = refs_le32(e + 16), len = refs_le32(e + 20);
		u32 flags = refs_le32(e + 24);
		bool user = flags & 1, required = flags & 4;

		if (len > MIB || (len && (off < VX_MD_TABLE ||
					  off > md_len || len > md_len - off))) {
			ret = img_fail(o, -REFS_EFSCORRUPTED,
				       "VHDX: metadata item outside its region");
			goto out;
		}
		for (k = 0; k < ARRAY_SIZE(known); k++)
			if (!user && guid_is(e, known[k]))
				break;
		if (k == ARRAY_SIZE(known)) {
			if (required) {
				char g[37];

				img_guid_text(e, g);
				ret = img_fail(o, -EOPNOTSUPP,
					       "VHDX: unknown required metadata item %s",
					       g);
				goto out;
			}
			continue;
		}
		if (it[k].found) {
			ret = img_fail(o, -REFS_EFSCORRUPTED,
				       "VHDX: metadata item twice");
			goto out;
		}
		it[k].found = true;
		it[k].off = md_off + off;
		it[k].len = len;
	}
out:
	free(t);
	return ret;
}

static int item_read(struct img *im, const struct item *it, void *buf,
		     u32 len)
{
	if (!it->found || it->len < len)
		return -REFS_EFSCORRUPTED;
	return img_fread(im, it->off, buf, len);
}

/* ---- parent ---- */

static int open_parent(struct img *im, struct img_open *o,
		       const struct item *loc)
{
	static const char *const keys[] = {
		"relative_path", "volume_path", "absolute_win32_path",
	};
	char key[64], val[4096], link1[64] = "", link2[64] = "", pguid[40];
	char paths[3][4096] = { "", "", "" };
	struct img_path cand[7];
	const char *cands[7];
	struct refs_img_info pinfo;
	u32 count, i, k, n = 0;
	u8 *b;
	int ret = -REFS_EFSCORRUPTED;

	if (!loc->found || loc->len < 20)
		return img_fail(o, -REFS_EFSCORRUPTED,
				"VHDX: differencing disk without a parent locator");
	b = malloc(loc->len);
	if (!b)
		return -ENOMEM;
	if (img_fread(im, loc->off, b, loc->len))
		goto bad;
	if (!guid_is(b, GUID_LOC_VHDX)) {
		ret = img_fail(o, -EOPNOTSUPP,
			       "VHDX: parent locator of an unknown type");
		goto out;
	}
	count = refs_le16(b + 18);
	if (count > (loc->len - 20) / 12)
		goto bad;
	for (i = 0; i < count; i++) {
		const u8 *e = b + 20 + 12 * i;
		u32 ko = refs_le32(e), vo = refs_le32(e + 4);
		u32 kl = refs_le16(e + 8), vl = refs_le16(e + 10);

		if (!ko || !vo || !kl || !vl || kl % 2 || vl % 2 ||
		    ko > loc->len || kl > loc->len - ko ||
		    vo > loc->len || vl > loc->len - vo)
			goto bad;
		if (img_utf16(b + ko, kl / 2, false, key, sizeof(key)) ||
		    img_utf16(b + vo, vl / 2, false, val, sizeof(val)))
			continue;
		if (!strcmp(key, "parent_linkage") && strlen(val) < sizeof(link1))
			memcpy(link1, val, strlen(val) + 1);
		else if (!strcmp(key, "parent_linkage2") &&
			 strlen(val) < sizeof(link2))
			memcpy(link2, val, strlen(val) + 1);
		for (k = 0; k < ARRAY_SIZE(keys); k++)
			if (!strcmp(key, keys[k]))
				snprintf(paths[k], sizeof(paths[k]), "%s",
					 val);
	}
	if (!link1[0])
		goto bad;
	for (k = 0; k < ARRAY_SIZE(keys); k++)
		if (paths[k][0] && n < 6)
			n += (u32)img_parent_paths(o, paths[k], true,
						   &cand[n], 7 - n);
	for (i = 0; i < n; i++)
		cands[i] = cand[i].p;
	ret = img_open_parent(o, cands, n, false, &im->parent, &pinfo);
	if (ret)
		goto out;
	if (pinfo.format != REFS_IMG_VHDX && pinfo.format != REFS_IMG_VHDX_DIFF) {
		ret = img_fail(o, -REFS_EFSCORRUPTED,
			       "parent of a differencing VHDX is %s",
			       refs_img_format_name(pinfo.format));
		goto out;
	}
	pguid[0] = '{';
	img_guid_text(pinfo.id, pguid + 1);
	strcat(pguid, "}");
	if (strcasecmp(pguid, link1) && strcasecmp(pguid, link2)) {
		/*
		 * Not the parent's GUID: anyone who sees the message could
		 * forge a matching parent with it (review finding 17)
		 */
		ret = img_fail(o, -REFS_EFSCORRUPTED,
			       "parent's DataWriteGuid does not match the differencing VHDX");
		goto out;
	}
	if (pinfo.lsector != ((struct vhdx *)im->fmt)->lss) {
		ret = img_fail(o, -REFS_EFSCORRUPTED,
			       "parent's logical sector size differs");
		goto out;
	}
	img_info_chain(o->info, &pinfo);
	ret = 0;
	goto out;
bad:
	ret = img_fail(o, -REFS_EFSCORRUPTED, "VHDX: damaged parent locator");
out:
	free(b);
	return ret;
}

/**
 * refs_vhdx_open() - open a VHDX image
 * @file: the image file; owned from now on, also on failure
 * @o: the open
 * @out: the virtual disk
 *
 * Return: 0, or a negative errno with the reason in @o->info->msg.
 */
int refs_vhdx_open(struct refs_dev *file, struct img_open *o,
		   struct refs_dev **out)
{
	struct refs_img_info *info = o->info;
	struct item it[6] = { 0 };
	u64 bat_off = 0, bat_len = 0, md_off = 0, md_len = 0, payload, sbb;
	u64 need;
	u8 hdr[VX_HDR_LEN], fp[8], v8[8], v4[4];
	struct vhdx *x;
	struct img *im;
	int ret;

	x = calloc(1, sizeof(*x));
	if (!x) {
		refs_dev_put(file);
		return -ENOMEM;
	}
	ret = img_create(file, o, &vx_ops, x, 0, &im);
	if (ret)
		return ret;
	info->format = REFS_IMG_VHDX;
	if (im->fsize < 2 * MIB) {
		ret = img_fail(o, -REFS_EFSCORRUPTED, "VHDX: file too short");
		goto fail;
	}
	ret = read_header(im, o, hdr);
	if (ret)
		goto fail;
	memcpy(info->id, hdr + 32, 16);		/* DataWriteGuid */
	info->has_id = true;
	if (!all_zero(hdr + 48, 16)) {
		ret = log_apply(im, o, hdr);
		if (ret)
			goto fail;
	}
	ret = regions(im, o, &bat_off, &bat_len, &md_off, &md_len);
	if (ret)
		goto fail;
	ret = md_items(im, o, md_off, md_len, it);
	if (ret)
		goto fail;
	ret = -REFS_EFSCORRUPTED;
	if (item_read(im, &it[0], fp, 8) || item_read(im, &it[1], v8, 8) ||
	    item_read(im, &it[3], v4, 4))
		goto bad;
	x->block = refs_le32(fp);
	x->diff = refs_le32(fp + 4) & 2;
	x->vsize = refs_le64(v8);
	x->lss = refs_le32(v4);
	if (!item_read(im, &it[4], v4, 4))
		x->pss = refs_le32(v4);
	if (x->block < MIB || x->block > 256 * MIB ||
	    (x->block & (x->block - 1)) ||
	    (x->lss != 512 && x->lss != 4096) || !x->vsize ||
	    x->vsize % x->lss || x->vsize > VX_MAX_VSIZE)
		goto bad;
	x->chunk_ratio = ((1ULL << 23) * x->lss) / x->block;
	payload = (x->vsize + x->block - 1) / x->block;
	sbb = (payload + x->chunk_ratio - 1) / x->chunk_ratio;
	need = x->diff ? sbb * (x->chunk_ratio + 1) :
	       payload + (payload - 1) / x->chunk_ratio;
	if (bat_len / 8 < need)
		goto bad;
	x->bat_off = bat_off;
	x->bat_entries = bat_len / 8;
	if (x->diff) {
		info->format = REFS_IMG_VHDX_DIFF;
		ret = open_parent(im, o, &it[5]);
		if (ret)
			goto fail;
	}
	info->vsize = x->vsize;
	info->block = x->block;
	info->lsector = x->lss;
	im->dev.size = x->vsize;
	*out = &im->dev;
	return 0;
bad:
	ret = img_fail(o, -REFS_EFSCORRUPTED, "VHDX: damaged metadata");
fail:
	img_destroy(im);
	return ret;
}
