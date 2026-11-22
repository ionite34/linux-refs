// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_supb_test.c - KUnit tests for superblock checks and the choice of a
 * copy (F-SUPB-001 to F-SUPB-017, spec 003 FR-020, FR-021). Test data is
 * invented.
 */
#include <kunit/test.h>

#include "../refs_supb.h"
#include "../refs_util.h"
#include "refs_build.h"

static const struct refs_bparams l314 = { 14, 4096, 128 };

/* Read the superblock of @vol through a memory device; frees @vol. */
static int read_supb(struct kunit *test, u8 *vol,
		     const struct refs_bparams *bp, struct refs_supb *sb)
{
	struct refs_dev *dev = NULL;
	struct refs_vbr v;
	int ret;

	KUNIT_EXPECT_EQ(test, rb_vbr_of(vol, bp, &v), 0);
	ret = refs_memdev_create(vol, rb_bytes(bp), &dev);
	refs_free(vol);
	if (ret)
		return ret;
	ret = refs_supb_read(dev, &v, sb);
	refs_dev_put(dev);
	return ret;
}

static u8 *copy_at(u8 *vol, const struct refs_bparams *bp, u64 lcn)
{
	return vol + lcn * bp->cluster_size;
}

static void supb_valid_layouts(struct kunit *test)
{
	struct refs_supb sb;
	unsigned int i;

	for (i = 0; i < RB_NLAYOUTS; i++) {
		const struct refs_bparams *bp = &rb_layouts[i];
		u8 *vol = rb_volume(bp);

		KUNIT_ASSERT_NOT_NULL(test, vol);
		KUNIT_ASSERT_EQ(test, read_supb(test, vol, bp, &sb), 0);
		KUNIT_EXPECT_EQ(test, sb.copy, 0);
		KUNIT_EXPECT_EQ(test, sb.lcn, REFS_SUPB_LCN);
		KUNIT_EXPECT_EQ(test, sb.ckpt_lcn[0], RB_CKPT_LCN0);
		KUNIT_EXPECT_EQ(test, sb.ckpt_lcn[1], RB_CKPT_LCN1);
		KUNIT_EXPECT_EQ(test, sb.volsig, RB_VOLSIG);
	}
}

/* Backups in order (F-SUPB-003, F-SUPB-004, F-SUPB-017) */
static void supb_backups(struct kunit *test)
{
	const struct refs_bparams *bp = &l314;
	struct refs_supb sb;
	u8 *vol;

	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	copy_at(vol, bp, REFS_SUPB_LCN)[0x60] ^= 1;
	KUNIT_ASSERT_EQ(test, read_supb(test, vol, bp, &sb), 0);
	KUNIT_EXPECT_EQ(test, sb.copy, 1);
	KUNIT_EXPECT_EQ(test, sb.lcn, bp->clusters - 2);

	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	copy_at(vol, bp, REFS_SUPB_LCN)[0x60] ^= 1;
	copy_at(vol, bp, bp->clusters - 2)[0x60] ^= 1;
	KUNIT_ASSERT_EQ(test, read_supb(test, vol, bp, &sb), 0);
	KUNIT_EXPECT_EQ(test, sb.copy, 2);
	KUNIT_EXPECT_EQ(test, sb.lcn, bp->clusters - 3);

	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	copy_at(vol, bp, REFS_SUPB_LCN)[0x60] ^= 1;
	copy_at(vol, bp, bp->clusters - 2)[0x60] ^= 1;
	copy_at(vol, bp, bp->clusters - 3)[0x60] ^= 1;
	KUNIT_EXPECT_EQ(test, read_supb(test, vol, bp, &sb), -REFS_EFSBADCRC);
}

/* No backups when the volume is not a whole number of clusters (F-SUPB-005) */
static void supb_inexact_no_backups(struct kunit *test)
{
	const struct refs_bparams *bp = &l314;
	struct refs_supb sb;
	u8 *vol = rb_volume(bp);

	KUNIT_ASSERT_NOT_NULL(test, vol);
	rb_put64(vol + REFS_VBR_SECTORS_OFF, rb_bytes(bp) / 512 - 1);
	rb_vbr_fix_csum(vol);
	KUNIT_ASSERT_EQ(test, read_supb(test, vol, bp, &sb), 0);

	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	rb_put64(vol + REFS_VBR_SECTORS_OFF, rb_bytes(bp) / 512 - 1);
	rb_vbr_fix_csum(vol);
	copy_at(vol, bp, REFS_SUPB_LCN)[0x60] ^= 1;
	KUNIT_EXPECT_EQ(test, read_supb(test, vol, bp, &sb), -REFS_EFSBADCRC);
}

/* Field checks of one copy, with the checksum made valid again */
static void supb_parse_refusals(struct kunit *test)
{
	const struct refs_bparams *bp = &l314;
	u32 cs = bp->cluster_size;
	u8 *vol = rb_volume(bp), *c;
	struct refs_supb sb;
	struct refs_vbr v;

	KUNIT_ASSERT_NOT_NULL(test, vol);
	KUNIT_ASSERT_EQ(test, rb_vbr_of(vol, bp, &v), 0);
	c = copy_at(vol, bp, REFS_SUPB_LCN);

	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb), 0);
	/* read at another LCN than the one it names (F-SUPB-006) */
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN + 1, &sb),
			-REFS_EFSCORRUPTED);

	memcpy(c, "SUPX", 4);
	rb_supb_fix_csum(c, cs);
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb),
			-REFS_EFSCORRUPTED);

	rb_supb(c, bp, REFS_SUPB_LCN);
	rb_put32(c + REFS_HDR_VERSION_OFF, 3);
	rb_supb_fix_csum(c, cs);
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb),
			-REFS_EFSCORRUPTED);

	/* self reference outside the cluster or of another size */
	rb_supb(c, bp, REFS_SUPB_LCN);
	rb_put32(c + REFS_SUPB_SELF_REF_OFF, cs - 0x10);
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb),
			-REFS_EFSCORRUPTED);
	rb_supb(c, bp, REFS_SUPB_LCN);
	rb_put32(c + REFS_SUPB_SELF_REF_LEN, 0x40);
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb),
			-REFS_EFSCORRUPTED);

	/* self reference naming another LCN (F-SUPB-015) */
	rb_supb(c, bp, REFS_SUPB_LCN);
	rb_put64(c + 0xD0, REFS_SUPB_LCN + 1);
	rb_supb_fix_csum(c, cs);
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb),
			-REFS_EFSCORRUPTED);

	/* unsupported checksum type in the self reference */
	rb_supb(c, bp, REFS_SUPB_LCN);
	c[0xD0 + REFS_REF_CSUM_TYPE_OFF] = 4;
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb),
			-EOPNOTSUPP);

	/* checkpoint list: count, position, LCNs (F-SUPB-010, F-SUPB-011) */
	rb_supb(c, bp, REFS_SUPB_LCN);
	rb_put32(c + REFS_SUPB_CKPT_COUNT_OFF, 3);
	rb_supb_fix_csum(c, cs);
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb),
			-REFS_EFSCORRUPTED);
	rb_supb(c, bp, REFS_SUPB_LCN);
	rb_put32(c + REFS_SUPB_CKPT_LIST_OFF, cs - 8);
	rb_supb_fix_csum(c, cs);
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb),
			-REFS_EFSCORRUPTED);
	rb_supb(c, bp, REFS_SUPB_LCN);
	rb_put64(c + 0xC8, bp->clusters);
	rb_supb_fix_csum(c, cs);
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb),
			-REFS_EFSCORRUPTED);
	rb_supb(c, bp, REFS_SUPB_LCN);
	rb_put64(c + 0xC0, 0);
	rb_supb_fix_csum(c, cs);
	KUNIT_EXPECT_EQ(test, refs_supb_parse(c, &v, REFS_SUPB_LCN, &sb),
			-REFS_EFSCORRUPTED);
	refs_free(vol);
}

static struct kunit_case refs_supb_test_cases[] = {
	KUNIT_CASE(supb_valid_layouts),
	KUNIT_CASE(supb_backups),
	KUNIT_CASE(supb_inexact_no_backups),
	KUNIT_CASE(supb_parse_refusals),
	{}
};

static struct kunit_suite refs_supb_test_suite = {
	.name = "refs_supb",
	.test_cases = refs_supb_test_cases,
};

kunit_test_suite(refs_supb_test_suite);
