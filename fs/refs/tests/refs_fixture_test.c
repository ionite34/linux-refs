// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_fixture_test.c - KUnit tests for the test fixtures themselves: the
 * overlay device (patched reads, base never changed) and the synthetic
 * volumes of every layout opened through an overlay, including damage
 * made through it (spec 003 T008, FR-092, FR-094). Test data is invented.
 */
#include <kunit/test.h>

#include "../refs_ckpt.h"
#include "../refs_util.h"
#include "refs_build.h"
#include "refs_overlay.h"

#define BASE_LEN 64

static void fill_base(u8 *b)
{
	unsigned int i;

	for (i = 0; i < BASE_LEN; i++)
		b[i] = i;
}

static void overlay_reads(struct kunit *test)
{
	static const u8 p1[4] = { 0xa0, 0xa1, 0xa2, 0xa3 };
	static const u8 p2[4] = { 0xb0, 0xb1, 0xb2, 0xb3 };
	static const u8 p3[4] = { 0xc0, 0xc1, 0xc2, 0xc3 };
	struct refs_dev *base = NULL, *ov = NULL;
	u8 b[BASE_LEN], buf[BASE_LEN];

	fill_base(b);
	KUNIT_ASSERT_EQ(test, refs_memdev_create(b, BASE_LEN, &base), 0);
	KUNIT_ASSERT_EQ(test, refs_overlay_create(base, &ov), 0);
	KUNIT_EXPECT_EQ(test, ov->size, BASE_LEN);
	KUNIT_EXPECT_EQ(test, refs_overlay_patch(ov, 10, p1, 4), 0);
	KUNIT_EXPECT_EQ(test, refs_overlay_patch(ov, 12, p2, 4), 0);
	KUNIT_EXPECT_EQ(test, refs_overlay_patch(ov, 60, p3, 4), 0);

	/* whole device: later patches win where they overlap */
	KUNIT_ASSERT_EQ(test, refs_dev_read(ov, 0, buf, BASE_LEN), 0);
	KUNIT_EXPECT_EQ(test, buf[9], 9);
	KUNIT_EXPECT_EQ(test, buf[10], 0xa0);
	KUNIT_EXPECT_EQ(test, buf[11], 0xa1);
	KUNIT_EXPECT_EQ(test, buf[12], 0xb0);
	KUNIT_EXPECT_EQ(test, buf[15], 0xb3);
	KUNIT_EXPECT_EQ(test, buf[16], 16);
	KUNIT_EXPECT_EQ(test, buf[63], 0xc3);

	/* ranges that cut through patches */
	KUNIT_ASSERT_EQ(test, refs_dev_read(ov, 11, buf, 2), 0);
	KUNIT_EXPECT_EQ(test, buf[0], 0xa1);
	KUNIT_EXPECT_EQ(test, buf[1], 0xb0);
	KUNIT_ASSERT_EQ(test, refs_dev_read(ov, 61, buf, 1), 0);
	KUNIT_EXPECT_EQ(test, buf[0], 0xc1);

	/* the base device still reads the original bytes */
	KUNIT_ASSERT_EQ(test, refs_dev_read(base, 0, buf, BASE_LEN), 0);
	KUNIT_EXPECT_MEMEQ(test, buf, b, BASE_LEN);

	/* patches and reads outside the device, bad arguments */
	KUNIT_EXPECT_EQ(test, refs_overlay_patch(ov, 62, p1, 4), -ERANGE);
	KUNIT_EXPECT_EQ(test, refs_overlay_patch(ov, U64_MAX, p1, 4), -ERANGE);
	KUNIT_EXPECT_EQ(test, refs_overlay_patch(ov, 0, p1, 0), -EINVAL);
	KUNIT_EXPECT_EQ(test, refs_overlay_patch(base, 0, p1, 1), -EINVAL);
	KUNIT_EXPECT_EQ(test, refs_dev_read(ov, 60, buf, 8), -ERANGE);

	/* flip through the overlay */
	KUNIT_EXPECT_EQ(test, rb_overlay_flip(ov, 20, 0x0f), 0);
	KUNIT_ASSERT_EQ(test, refs_dev_read(ov, 20, buf, 1), 0);
	KUNIT_EXPECT_EQ(test, buf[0], 20 ^ 0x0f);
	refs_dev_put(ov);	/* releases the base too */
}

/* Open VBR, superblock and checkpoint of @dev */
static int open_meta(struct refs_dev *dev, struct refs_vbr *v,
		     struct refs_supb *sb, struct refs_ckpt *ck)
{
	u8 sec[REFS_VBR_SECTOR_SIZE];
	int ret;

	ret = refs_dev_read(dev, 0, sec, sizeof(sec));
	if (!ret)
		ret = refs_vbr_parse(sec, sizeof(sec), dev->size, false, v);
	if (!ret)
		ret = refs_supb_read(dev, v, sb);
	if (!ret)
		ret = refs_ckpt_read(dev, v, sb, ck);
	return ret;
}

static struct refs_dev *layout_overlay(struct kunit *test,
				       const struct refs_bparams *bp)
{
	struct refs_dev *dev = NULL, *ov = NULL;

	KUNIT_EXPECT_EQ(test, rb_volume_dev(bp, &dev), 0);
	if (!dev)
		return NULL;
	KUNIT_EXPECT_EQ(test, refs_overlay_create(dev, &ov), 0);
	return ov;
}

static void fixture_layouts_open(struct kunit *test)
{
	struct refs_vbr v;
	struct refs_supb sb;
	struct refs_ckpt ck;
	unsigned int i;

	for (i = 0; i < RB_NLAYOUTS; i++) {
		struct refs_dev *ov = layout_overlay(test, &rb_layouts[i]);

		KUNIT_ASSERT_NOT_NULL(test, ov);
		KUNIT_EXPECT_EQ(test, open_meta(ov, &v, &sb, &ck), 0);
		KUNIT_EXPECT_EQ(test, v.minor, rb_layouts[i].minor);
		KUNIT_EXPECT_EQ(test, sb.copy, 0);
		KUNIT_EXPECT_EQ(test, ck.copy, 1);
		refs_dev_put(ov);
	}
}

static void ed_minor15(u8 *buf, void *ctx)
{
	buf[REFS_VBR_MINOR_OFF] = 15;
}

static void ed_clock_tie(u8 *buf, void *ctx)
{
	rb_put64(buf + REFS_HDR_CLOCK_OFF, RB_CKPT_CLOCK0);
	rb_put64(buf + REFS_CKPT_CLOCK_OFF, RB_CKPT_CLOCK0);
}

/* Damage made through the overlay, with and without checksum repair */
static void fixture_damage(struct kunit *test)
{
	unsigned int i;

	for (i = 0; i < RB_NLAYOUTS; i++) {
		const struct refs_bparams *bp = &rb_layouts[i];
		u32 cs = bp->cluster_size;
		struct refs_vbr v;
		struct refs_supb sb;
		struct refs_ckpt ck;
		struct refs_dev *ov;

		/* damaged primary superblock: backup 1 */
		ov = layout_overlay(test, bp);
		KUNIT_ASSERT_NOT_NULL(test, ov);
		KUNIT_ASSERT_EQ(test, rb_overlay_flip(ov, REFS_SUPB_LCN * cs + 0x60,
						      1), 0);
		KUNIT_EXPECT_EQ(test, open_meta(ov, &v, &sb, &ck), 0);
		KUNIT_EXPECT_EQ(test, sb.copy, 1);
		refs_dev_put(ov);

		/* damaged newest checkpoint: the older copy */
		ov = layout_overlay(test, bp);
		KUNIT_ASSERT_NOT_NULL(test, ov);
		KUNIT_ASSERT_EQ(test, rb_overlay_flip(ov, RB_CKPT_LCN1 * cs + 0x7C,
						      1), 0);
		KUNIT_EXPECT_EQ(test, open_meta(ov, &v, &sb, &ck), 0);
		KUNIT_EXPECT_EQ(test, ck.copy, 0);
		KUNIT_EXPECT_FALSE(test, ck.other_valid);
		refs_dev_put(ov);

		/* repaired checksum: the edit itself decides */
		ov = layout_overlay(test, bp);
		KUNIT_ASSERT_NOT_NULL(test, ov);
		KUNIT_ASSERT_EQ(test, rb_overlay_edit(ov, RB_CKPT_LCN1 * cs, cs,
						      ed_clock_tie, NULL,
						      RB_FIX_CKPT), 0);
		KUNIT_EXPECT_EQ(test, open_meta(ov, &v, &sb, &ck), 0);
		KUNIT_EXPECT_EQ(test, ck.copy, 0);
		KUNIT_EXPECT_TRUE(test, ck.other_valid);
		refs_dev_put(ov);

		ov = layout_overlay(test, bp);
		KUNIT_ASSERT_NOT_NULL(test, ov);
		KUNIT_ASSERT_EQ(test, rb_overlay_edit(ov, 0, REFS_VBR_SECTOR_SIZE,
						      ed_minor15, NULL,
						      RB_FIX_VBR), 0);
		KUNIT_EXPECT_EQ(test, open_meta(ov, &v, &sb, &ck), -EOPNOTSUPP);
		refs_dev_put(ov);
	}
}

static struct kunit_case refs_fixture_test_cases[] = {
	KUNIT_CASE(overlay_reads),
	KUNIT_CASE(fixture_layouts_open),
	KUNIT_CASE(fixture_damage),
	{}
};

static struct kunit_suite refs_fixture_test_suite = {
	.name = "refs_fixture",
	.test_cases = refs_fixture_test_cases,
};

kunit_test_suite(refs_fixture_test_suite);
