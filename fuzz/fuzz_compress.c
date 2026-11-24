// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_compress.c - libFuzzer harness for compressed containers (spec 013
 * T008): the container row's compression fields, global root 10's bitmap
 * and header rows, the compressed stream and its units, and the codecs.
 *
 * Input: a selector byte, a variant byte, a 16-bit offset, then bytes.
 * Selector: layout (bit 0: 3.14 with 4 KiB or 64 KiB clusters), format
 * (bit 1: LZ4 or ZSTD), target (sel >> 2 % 4): 0 the root 10 page, 1 the
 * container table page (root 7), 2 the compressed stream in container 5,
 * 3 the codec directly (the bytes as a unit, the offset as its length).
 * Variant (% NVARIANTS): 0 a sound volume, 1 to RB_CZ_NFAULTS - 1 the
 * builder's defects (enum rb_cz_fault), then 3.7, format 3, three ranges
 * with the multi-range switch off, format 9 (4 KiB clusters for all but
 * 0). For targets 0 to 2 the bytes overwrite the target at the offset
 * through an overlay of that builder volume (container 4 compressed,
 * rb_cz), then the volume is opened and container 4 read cluster by
 * cluster and in runs. Checksums never reject (REFS_FUZZING).
 */
#include "fuzz_common.h"
#include "refs_volume.h"
#include "tests/refs_overlay.h"

#define CZ_BITMAP	(0x3FFULL | 0xFFFFFFF000ULL | (0x3FULL << 48))

enum {
	V_V37 = RB_CZ_NFAULTS,	/* the 3.7 layout (refused below 3.14) */
	V_FORMAT3,		/* format 3 (behind its switch) */
	V_MANY_RANGES,		/* three ranges, the multi-range switch off */
	V_FORMAT9,		/* an unknown format */
	NVARIANTS
};

static struct {
	struct refs_dev *dev;
	bool tried;
	u64 root10;	/* byte offset of root 10's page */
	u64 cont;	/* byte offset of the container table page */
	u32 page;	/* page size */
	u32 cs;		/* cluster size */
} cv[2][2][NVARIANTS];

/* The overlay owns its base: it gets a borrowing device over ours */
static int borrow_read(struct refs_dev *dev, u64 off, void *buf, size_t len)
{
	return refs_dev_read(dev->priv, off, buf, len);
}

static const struct refs_dev_ops borrow_ops = { .read = borrow_read };

/* The base volume of a layout, format and variant, built once (or NULL) */
static struct refs_dev *base(unsigned int l, unsigned int f, unsigned int var)
{
	struct rb_cz z = { f ? REFS_CZ_FORMAT_ZSTD : REFS_CZ_FORMAT_LZ4,
			   CZ_BITMAP, 2, 2, RB_CZ_OK, RB_CZ_SUM_CRC32C };
	struct rb_vol_opts o = { .nobj = 3, .per_leaf = 8, .cz = &z };
	struct refs_bparams bp = rb_layouts[l ? 5 : 2];
	struct refs_volume *vol;
	u64 lcn;
	u8 *img;

	if (cv[l][f][var].tried)
		return cv[l][f][var].dev;
	cv[l][f][var].tried = true;
	if (var < RB_CZ_NFAULTS)
		z.fault = var;
	else if (var == V_V37)
		bp = rb_layouts[1];
	else if (var == V_FORMAT3)
		z.format = REFS_CZ_FORMAT_LZ4_HW;
	else if (var == V_FORMAT9)
		z.format = 9;
	else if (var == V_MANY_RANGES)
		z.nranges = 3;
	bp.clusters = RB_BIG_CLUSTERS;
	img = rb_volume_ex(&bp, &o);
	if (!img)
		return NULL;
	FUZZ_ASSERT(!refs_memdev_create(img, rb_bytes(&bp),
					&cv[l][f][var].dev));
	refs_free(img);
	FUZZ_ASSERT(!refs_volume_open(cv[l][f][var].dev, NULL, &vol));
	FUZZ_ASSERT(!refs_vlcn_to_lcn(&vol->cmap,
				      vol->ck.roots[REFS_ROOT_COMPRESSION].lcn[0],
				      &lcn));
	cv[l][f][var].root10 = lcn * bp.cluster_size;
	cv[l][f][var].cont = vol->ck.roots[REFS_ROOT_CONTAINER].lcn[0] *
			     bp.cluster_size;
	cv[l][f][var].page = rb_page_size(&bp);
	cv[l][f][var].cs = bp.cluster_size;
	refs_volume_close(vol);
	return cv[l][f][var].dev;
}

/* Container 4 read cluster by cluster and in runs; results checked */
static void read_cont4(struct refs_volume *vol)
{
	static u8 buf[4 * 65536];
	u32 cs = vol->vbr.cluster_size, ci;
	u64 off, lcn, count;

	if (refs_vlcn_map(&vol->cmap, 4ULL * 2 * vol->cmap.n, vol->cmap.n,
			  &lcn, &count, &ci) != REFS_XLAT_COMPRESSED)
		return;
	FUZZ_ASSERT(lcn == 0 && count == vol->cmap.n && ci < vol->cmap.count);
	if (refs_cz_check(vol, ci))
		return;
	for (off = 0; off < count; off++)
		refs_cz_read(vol, ci, off, 7, buf, cs - 7);
	for (off = 0; off + 4 <= count; off += 3)
		refs_cz_read(vol, ci, off, cs / 2, buf, 3 * cs);
}

static void codec(u16 format, const u8 *src, u32 slen, u32 dlen)
{
	static void *ctx;
	u8 *dst = malloc(dlen ? dlen : 1);

	FUZZ_ASSERT(dst);
	refs_decompress(&ctx, format, src, slen, dst, dlen);
	free(dst);
}

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	struct refs_dev borrowed = { &borrow_ops, NULL, 0 };
	unsigned int l, f, target, var;
	struct refs_volume *vol;
	struct refs_dev *ov, *dev;
	u64 at;
	u16 off;

	if (size < 5 || size > 65536)
		return 0;
	refs_user_set_log_quiet(true);
	l = data[0] & 1;
	f = data[0] >> 1 & 1;
	target = data[0] >> 2 & 3;
	var = data[1] % NVARIANTS;
	off = refs_le16(data + 2);
	data += 4;
	size -= 4;
	if (target == 3) {
		codec(f ? REFS_CZ_FORMAT_ZSTD : REFS_CZ_FORMAT_LZ4, data, size,
		      off * 4U);
		return 0;
	}
	if (var)
		l = 0;		/* the variants on 4 KiB clusters only */
	dev = base(l, f, var);
	if (!dev)
		return 0;
	switch (target) {
	case 0:
		at = cv[l][f][var].root10 + off % cv[l][f][var].page;
		break;
	case 1:
		at = cv[l][f][var].cont + off % cv[l][f][var].page;
		break;
	default:
		at = (u64)RB_CZ_STREAM_START * cv[l][f][var].cs + off * 16ULL;
		break;
	}
	borrowed.priv = dev;
	borrowed.size = dev->size;
	FUZZ_ASSERT(!refs_overlay_create(&borrowed, &ov));
	if (at + size <= ov->size)
		FUZZ_ASSERT(!refs_overlay_patch(ov, at, data, size));
	if (!refs_volume_open(ov, NULL, &vol)) {
		/* everything on but the multi-range switch of V_MANY_RANGES */
		vol->cz_allow = var == V_MANY_RANGES ? REFS_CZ_ALLOW_FORMAT3 :
				~0U;
		read_cont4(vol);
		refs_volume_close(vol);
	}
	refs_dev_put(ov);
	return 0;
}
