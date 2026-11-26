// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_vhd.c - dynamic and differencing VHD images (spec 021 FR-004), from
 * Microsoft's public "Virtual Hard Disk Image Format Specification" 1.0:
 * the footer (also its copy at offset 0), the dynamic disk header, the
 * block allocation table and the per-block sector bitmap, and the Windows
 * parent locators (W2ru relative, W2ku absolute; UTF-16LE). The fixed VHD
 * is handled in refs_img.c (its data is the file before the footer).
 *
 * A sector whose bitmap bit is 1 is read from this file; 0 means "never
 * written here": zeros in a dynamic disk, the parent in a differencing one.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "refs_img_int.h"

#define VHD_FOOTER		512
#define VHD_HDR			1024
#define VHD_UNUSED		0xFFFFFFFFU
#define VHD_MAX_BLOCK		(256U << 20)
#define VHD_LOCATORS		8
#define VHD_W2RU		0x57327275U
#define VHD_W2KU		0x57326B75U

struct vhd {
	u64 vsize;
	u64 bat_off;
	u32 entries;
	u32 block;		/* data bytes per block */
	u32 bm_bytes;		/* bitmap bytes, rounded up to a sector */
};

static int vhd_map(struct img *im, u64 voff, u64 maxlen, struct img_ext *e)
{
	struct vhd *v = im->fmt;
	u64 blk = voff / v->block, in = voff % v->block, start, n;
	u32 bat, s, last, first_bit, i;
	u8 raw[4], bm[64];
	int ret;

	e->len = img_min(maxlen, v->block - in);
	if (blk >= v->entries)
		return -EIO;
	ret = img_tc_read(im, v->bat_off + blk * 4, raw, 4);
	if (ret)
		return ret;
	bat = img_be32(raw);
	if (bat == VHD_UNUSED) {
		e->kind = IMG_PARENT;
		return 0;
	}
	start = (u64)bat * 512;
	if (start > im->fsize || v->bm_bytes + (u64)v->block > im->fsize - start)
		return -EIO;
	/* the run of sectors with the same bitmap bit as the first one */
	s = (u32)(in / 512);
	last = (u32)((in + e->len - 1) / 512);
	first_bit = 2;
	for (i = s; i <= last; ) {
		u32 byte = i / 8, chunk = img_min((u32)sizeof(bm),
						  last / 8 - byte + 1), j;

		ret = img_tc_read(im, start + byte, bm, chunk);
		if (ret)
			return ret;
		for (j = i; j <= last && j / 8 < byte + chunk; j++) {
			u32 bit = bm[j / 8 - byte] >> (7 - j % 8) & 1;

			if (first_bit == 2)
				first_bit = bit;
			else if (bit != first_bit)
				goto run_end;
		}
		i = j;
		continue;
run_end:
		n = (u64)j * 512 - in;
		e->len = img_min(e->len, n);
		break;
	}
	if (first_bit) {
		e->kind = IMG_DATA;
		e->foff = start + v->bm_bytes + in;
	} else {
		e->kind = IMG_PARENT;
	}
	return 0;
}

static void vhd_release(struct img *im)
{
	free(im->fmt);
}

static const struct img_ops vhd_ops = {
	.map = vhd_map,
	.release = vhd_release,
};

static bool sum_ok(const u8 *p, u32 len, u32 csum_off)
{
	u32 sum = 0, i;

	for (i = 0; i < len; i++)
		if (i < csum_off || i >= csum_off + 4)
			sum += p[i];
	return ~sum == img_be32(p + csum_off);
}

/* The footer: the one at the end, or its copy at offset 0 */
static int read_footer(struct img *im, u8 *f)
{
	int ret;

	ret = img_fread(im, im->fsize - VHD_FOOTER, f, VHD_FOOTER);
	if (!ret && !memcmp(f, "conectix", 8) && sum_ok(f, VHD_FOOTER, 64))
		return 0;
	ret = img_fread(im, 0, f, VHD_FOOTER);
	if (!ret && !memcmp(f, "conectix", 8) && sum_ok(f, VHD_FOOTER, 64))
		return 0;
	return -REFS_EFSCORRUPTED;
}

static int open_parent(struct img *im, struct img_open *o, const u8 *h)
{
	char path[4096];
	struct img_path cand[2 * VHD_LOCATORS + 1];
	const char *cands[2 * VHD_LOCATORS + 1];
	struct refs_img_info pinfo;
	u32 n = 0, i, k, pass;
	int ret;

	/* W2ru (relative) first, then W2ku (absolute), then the name */
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < VHD_LOCATORS; i++) {
			const u8 *l = h + 576 + 24 * i;
			u32 code = img_be32(l), len = img_be32(l + 8);
			u64 off = img_be64(l + 16);
			u8 *buf;

			if (code != (pass ? VHD_W2KU : VHD_W2RU) || !len ||
			    len > 8192 || len % 2 || off > im->fsize ||
			    len > im->fsize - off)
				continue;
			buf = malloc(len);
			if (!buf)
				return -ENOMEM;
			ret = img_fread(im, off, buf, len);
			if (!ret)
				ret = img_utf16(buf, len / 2, false, path,
						sizeof(path));
			free(buf);
			if (ret)
				continue;
			k = (u32)img_parent_paths(o, path, true, &cand[n],
						  2 * VHD_LOCATORS + 1 - n);
			n += k;
		}
	}
	if (!img_utf16(h + 64, 256, true, path, sizeof(path)) &&
	    n < 2 * VHD_LOCATORS)
		n += (u32)img_parent_paths(o, path, true, &cand[n],
					   2 * VHD_LOCATORS + 1 - n);
	for (i = 0; i < n; i++)
		cands[i] = cand[i].p;
	ret = img_open_parent(o, cands, n, false, &im->parent, &pinfo);
	if (ret)
		return ret;
	if (pinfo.format != REFS_IMG_VHD_FIXED &&
	    pinfo.format != REFS_IMG_VHD_DYNAMIC &&
	    pinfo.format != REFS_IMG_VHD_DIFF)
		return img_fail(o, -REFS_EFSCORRUPTED,
				"parent of a differencing VHD is %s",
				refs_img_format_name(pinfo.format));
	if (!pinfo.has_id || memcmp(pinfo.id, h + 40, 16))
		return img_fail(o, -REFS_EFSCORRUPTED,
				"parent's unique ID does not match the differencing VHD");
	img_info_chain(o->info, &pinfo);
	return 0;
}

/**
 * refs_vhd_open() - open a dynamic or differencing VHD
 * @file: the image file; owned from now on, also on failure
 * @o: the open
 * @out: the virtual disk
 *
 * Return: 0, or a negative errno with the reason in @o->info->msg.
 */
int refs_vhd_open(struct refs_dev *file, struct img_open *o,
		  struct refs_dev **out)
{
	struct refs_img_info *info = o->info;
	u8 f[VHD_FOOTER], h[VHD_HDR];
	u64 hoff, need;
	struct vhd *v;
	struct img *im;
	u32 type;
	int ret;

	v = calloc(1, sizeof(*v));
	if (!v) {
		refs_dev_put(file);
		return -ENOMEM;
	}
	ret = img_create(file, o, &vhd_ops, v, 0, &im);
	if (ret)
		return ret;
	info->format = REFS_IMG_VHD_DYNAMIC;
	if (im->fsize < 3 * VHD_FOOTER || read_footer(im, f))
		goto bad;
	type = img_be32(f + 60);
	if (type != 3 && type != 4)
		goto bad;
	info->format = type == 4 ? REFS_IMG_VHD_DIFF : REFS_IMG_VHD_DYNAMIC;
	memcpy(info->id, f + 68, 16);
	info->has_id = true;
	v->vsize = img_be64(f + 48);
	hoff = img_be64(f + 16);
	if (hoff > im->fsize || VHD_HDR > im->fsize - hoff ||
	    img_fread(im, hoff, h, VHD_HDR) || memcmp(h, "cxsparse", 8) ||
	    !sum_ok(h, VHD_HDR, 36))
		goto bad;
	v->bat_off = img_be64(h + 16);
	v->entries = img_be32(h + 28);
	v->block = img_be32(h + 32);
	if (v->block < 512 || v->block > VHD_MAX_BLOCK ||
	    (v->block & (v->block - 1)) || !v->vsize || v->vsize % 512)
		goto bad;
	v->bm_bytes = ((v->block / 512 + 7) / 8 + 511) & ~511U;
	need = (v->vsize - 1) / v->block + 1;
	if (v->entries < need || v->bat_off > im->fsize ||
	    (u64)v->entries * 4 > im->fsize - v->bat_off)
		goto bad;
	if (type == 4) {
		ret = open_parent(im, o, h);
		if (ret)
			goto fail;
	}
	info->vsize = v->vsize;
	info->block = v->block;
	info->lsector = 512;
	im->dev.size = v->vsize;
	*out = &im->dev;
	return 0;
bad:
	ret = img_fail(o, -REFS_EFSCORRUPTED, "damaged %s header",
		       refs_img_format_name(info->format));
fail:
	img_destroy(im);
	return ret;
}
