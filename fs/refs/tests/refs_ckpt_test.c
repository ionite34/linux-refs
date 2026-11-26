// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_ckpt_test.c - KUnit tests for checkpoint checks, the choice of a
 * copy and the root list (F-CKPT-001 to F-CKPT-028, spec 003 FR-030 to
 * FR-032). Test data is invented.
 */
#include <kunit/test.h>

#include "../refs_ckpt.h"
#include "../refs_util.h"
#include "refs_build.h"

static const struct refs_bparams l314 = { 14, 4096, 128 };
static const struct refs_bparams l37 = { 7, 4096, 128 };

/* Choose a checkpoint of @vol through a memory device; frees @vol. */
static int read_ckpt_which(struct kunit *test, u8 *vol,
			   const struct refs_bparams *bp, bool older,
			   struct refs_ckpt *ck)
{
	struct refs_dev *dev = NULL;
	struct refs_supb sb;
	struct refs_vbr v;
	int ret;

	KUNIT_EXPECT_EQ(test, rb_vbr_of(vol, bp, &v), 0);
	ret = refs_memdev_create(vol, rb_bytes(bp), &dev);
	refs_free(vol);
	if (ret)
		return ret;
	ret = refs_supb_read(dev, &v, &sb);
	if (!ret)
		ret = refs_ckpt_read_which(dev, &v, &sb, older, ck);
	refs_dev_put(dev);
	return ret;
}

static int read_ckpt(struct kunit *test, u8 *vol,
		     const struct refs_bparams *bp, struct refs_ckpt *ck)
{
	return read_ckpt_which(test, vol, bp, false, ck);
}

static u8 *ckpt_at(u8 *vol, const struct refs_bparams *bp, int copy)
{
	return vol + (copy ? RB_CKPT_LCN1 : RB_CKPT_LCN0) * bp->cluster_size;
}

static void ckpt_valid_layouts(struct kunit *test)
{
	struct refs_ckpt ck;
	unsigned int i, j;

	for (i = 0; i < RB_NLAYOUTS; i++) {
		const struct refs_bparams *bp = &rb_layouts[i];
		u32 cpp = bp->cluster_size == 4096 ? 4 : 1;
		u8 *vol = rb_volume(bp);

		KUNIT_ASSERT_NOT_NULL(test, vol);
		KUNIT_ASSERT_EQ(test, read_ckpt(test, vol, bp, &ck), 0);
		/* the newer copy wins (F-CKPT-002) */
		KUNIT_EXPECT_EQ(test, ck.copy, 1);
		KUNIT_EXPECT_EQ(test, ck.lcn, RB_CKPT_LCN1);
		KUNIT_EXPECT_EQ(test, ck.clock, RB_CKPT_CLOCK1);
		KUNIT_EXPECT_TRUE(test, ck.other_valid);
		KUNIT_EXPECT_EQ(test, ck.other_clock, RB_CKPT_CLOCK0);
		KUNIT_EXPECT_EQ(test, ck.major, 3);
		KUNIT_EXPECT_EQ(test, ck.minor, bp->minor);
		KUNIT_EXPECT_EQ(test, ck.ref_size, rb_ref_size(bp));
		for (j = 0; j < REFS_CKPT_ROOT_COUNT; j++) {
			bool real = refs_global_roots[j].real;

			/* roots 7 and 8: the container table pages */
			if (j == REFS_ROOT_CONTAINER || j == REFS_ROOT_CONTAINER2) {
				u64 first = RB_PAGE_AREA + cpp *
					(j == REFS_ROOT_CONTAINER ? RB_SLOT_CONT :
								    RB_SLOT_CONT2);

				KUNIT_EXPECT_EQ(test, ck.roots[j].lcn[0], first);
				KUNIT_EXPECT_EQ(test, ck.roots[j].lcn[cpp - 1],
						first + cpp - 1);
			} else if (real) {
				KUNIT_EXPECT_LT(test, ck.roots[j].lcn[0],
						RB_CONT2_START);
			} else {
				/* virtual LCNs in container 3 */
				KUNIT_EXPECT_GE(test, ck.roots[j].lcn[0],
						RB_CONT3_START + RB_CONT3_VDELTA);
			}
			KUNIT_EXPECT_EQ(test, ck.roots[j].csum_type,
					REFS_CSUM_CRC64);
		}
	}
}

/* Choice between the copies (F-CKPT-002) */
static void ckpt_choice(struct kunit *test)
{
	const struct refs_bparams *bp = &l314;
	u32 cs = bp->cluster_size;
	struct refs_ckpt ck;
	u8 *vol, *c;

	/* equal clocks: the first copy */
	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	c = ckpt_at(vol, bp, 1);
	rb_put64(c + REFS_HDR_CLOCK_OFF, RB_CKPT_CLOCK0);
	rb_put64(c + REFS_CKPT_CLOCK_OFF, RB_CKPT_CLOCK0);
	rb_ckpt_fix_csum(c, cs);
	KUNIT_ASSERT_EQ(test, read_ckpt(test, vol, bp, &ck), 0);
	KUNIT_EXPECT_EQ(test, ck.copy, 0);

	/* newer copy damaged: the older one, other not valid */
	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	ckpt_at(vol, bp, 1)[0x7C] ^= 1;
	KUNIT_ASSERT_EQ(test, read_ckpt(test, vol, bp, &ck), 0);
	KUNIT_EXPECT_EQ(test, ck.copy, 0);
	KUNIT_EXPECT_FALSE(test, ck.other_valid);

	/* older copy damaged */
	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	ckpt_at(vol, bp, 0)[0x7C] ^= 1;
	KUNIT_ASSERT_EQ(test, read_ckpt(test, vol, bp, &ck), 0);
	KUNIT_EXPECT_EQ(test, ck.copy, 1);
	KUNIT_EXPECT_FALSE(test, ck.other_valid);

	/* both damaged */
	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	ckpt_at(vol, bp, 0)[0x7C] ^= 1;
	ckpt_at(vol, bp, 1)[0x7C] ^= 1;
	KUNIT_EXPECT_EQ(test, read_ckpt(test, vol, bp, &ck), -REFS_EFSBADCRC);
}

/* The clean-dismount mark on 3.x: the payload length (F-CKPT-048) */
static void ckpt_clean_mark(struct kunit *test)
{
	const struct refs_bparams *bp = &l314;
	u32 cs = bp->cluster_size;
	struct refs_ckpt ck;
	struct refs_vbr v;
	u8 *vol, *c;

	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	KUNIT_ASSERT_EQ(test, rb_vbr_of(vol, bp, &v), 0);
	c = ckpt_at(vol, bp, 0);
	KUNIT_ASSERT_EQ(test, refs_ckpt_parse(c, &v, RB_CKPT_LCN0, &ck), 0);
	KUNIT_EXPECT_FALSE(test, ck.unclean);		/* payload 0x20 */
	rb_put32(c + REFS_CKPT_PAYLOAD_LEN, 0);
	rb_ckpt_fix_csum(c, cs);
	KUNIT_ASSERT_EQ(test, refs_ckpt_parse(c, &v, RB_CKPT_LCN0, &ck), 0);
	KUNIT_EXPECT_TRUE(test, ck.unclean);
	refs_free(vol);

	/* newest (copy 1) without payload: the older one reports it too */
	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	c = ckpt_at(vol, bp, 1);
	rb_put32(c + REFS_CKPT_PAYLOAD_LEN, 0);
	rb_ckpt_fix_csum(c, cs);
	KUNIT_ASSERT_EQ(test, read_ckpt_which(test, vol, bp, true, &ck), 0);
	KUNIT_EXPECT_EQ(test, ck.copy, 0);
	KUNIT_EXPECT_TRUE(test, ck.unclean);
}

/* The older checkpoint (release 1.5 F1, F-CKPT-049) */
static void ckpt_older(struct kunit *test)
{
	const struct refs_bparams *bp = &l314;
	u32 cs = bp->cluster_size;
	struct refs_ckpt ck;
	u8 *vol, *c;

	/* the copy with the lower clock */
	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	KUNIT_ASSERT_EQ(test, read_ckpt_which(test, vol, bp, true, &ck), 0);
	KUNIT_EXPECT_EQ(test, ck.clock, RB_CKPT_CLOCK0);
	KUNIT_EXPECT_EQ(test, ck.copy, 0);
	KUNIT_EXPECT_TRUE(test, ck.other_valid);
	KUNIT_EXPECT_EQ(test, ck.other_clock, RB_CKPT_CLOCK1);

	/* equal clocks: no older copy */
	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	c = ckpt_at(vol, bp, 1);
	rb_put64(c + REFS_HDR_CLOCK_OFF, RB_CKPT_CLOCK0);
	rb_put64(c + REFS_CKPT_CLOCK_OFF, RB_CKPT_CLOCK0);
	rb_ckpt_fix_csum(c, cs);
	KUNIT_EXPECT_EQ(test, read_ckpt_which(test, vol, bp, true, &ck),
			-ENOENT);

	/* one copy damaged: no older copy (never the newest instead) */
	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	ckpt_at(vol, bp, 0)[0x7C] ^= 1;
	KUNIT_EXPECT_EQ(test, read_ckpt_which(test, vol, bp, true, &ck),
			-ENOENT);
	vol = rb_volume(bp);
	KUNIT_ASSERT_NOT_NULL(test, vol);
	ckpt_at(vol, bp, 1)[0x7C] ^= 1;
	KUNIT_EXPECT_EQ(test, read_ckpt_which(test, vol, bp, true, &ck),
			-ENOENT);
}

/* Parse one copy of @bp after @edit; returns refs_ckpt_parse()'s result */
static int parse_edited(struct kunit *test, const struct refs_bparams *bp,
			void (*edit)(u8 *c))
{
	u32 cs = bp->cluster_size;
	u8 *vol = rb_volume(bp), *c;
	struct refs_ckpt ck;
	struct refs_vbr v;
	int ret;

	KUNIT_ASSERT_NOT_NULL(test, vol);
	KUNIT_ASSERT_EQ(test, rb_vbr_of(vol, bp, &v), 0);
	c = ckpt_at(vol, bp, 0);
	edit(c);
	rb_ckpt_fix_csum(c, cs);
	ret = refs_ckpt_parse(c, &v, RB_CKPT_LCN0, &ck);
	refs_free(vol);
	return ret;
}

static void ed_none(u8 *c)
{
}

static void ed_sig(u8 *c)
{
	memcpy(c, "CHKX", 4);
}

static void ed_hdr_clock(u8 *c)
{
	rb_put64(c + REFS_HDR_CLOCK_OFF, RB_CKPT_CLOCK0 + 1);
}

static void ed_self_lcn(u8 *c)
{
	rb_put64(c + REFS_HDR_SELF_LCN_OFF, RB_CKPT_LCN0 + 1);
}

static void ed_ref_size(u8 *c)
{
	rb_put32(c + REFS_CKPT_REF_SIZE_OFF, 0x40);
}

static void ed_root_count(u8 *c)
{
	rb_put32(c + REFS_CKPT_ROOT_COUNT_OFF, 12);
}

static void ed_minor(u8 *c)
{
	rb_put16(c + REFS_CKPT_MINOR_OFF, 7);
}

static void ed_payload_early(u8 *c)
{
	rb_put32(c + REFS_CKPT_PAYLOAD_OFF, 0x90);
}

static void ed_payload_out(u8 *c)
{
	rb_put32(c + REFS_CKPT_PAYLOAD_OFF, 4096 - 0x10);
}

static void ed_no_payload(u8 *c)
{
	rb_put32(c + REFS_CKPT_PAYLOAD_OFF, 0);
	rb_put32(c + REFS_CKPT_PAYLOAD_LEN, 0);
}

/* direct list (3.7): offsets of root 0 */
static void ed_direct_misaligned(u8 *c)
{
	rb_put32(c + REFS_CKPT_ROOT_LIST_OFF, 0x13C);
}

static void ed_direct_in_list(u8 *c)
{
	rb_put32(c + REFS_CKPT_ROOT_LIST_OFF, 0x98);
}

static void ed_direct_out(u8 *c)
{
	rb_put32(c + REFS_CKPT_ROOT_LIST_OFF, 4096 - 0x60);
}

static void ed_indirect_on_37(u8 *c)
{
	rb_put32(c + REFS_CKPT_FLAGS_OFF, 0x2 | REFS_CKPT_FLAG_INDIRECT);
}

/* indirect list (3.14): array at 0xB0, 0x38 bytes */
static void ed_indirect_in_array(u8 *c)
{
	rb_put32(c + 0xB0, 0xB8);
}

static void ed_indirect_short(u8 *c)
{
	rb_put32(c + REFS_CKPT_ROOT_ARRAY_LEN_OFF, 4 * 12);
}

static void ed_indirect_out(u8 *c)
{
	rb_put32(c + REFS_CKPT_ROOT_LIST_OFF, 4096 - 0x20);
}

static void ed_direct_on_314(u8 *c)
{
	rb_put32(c + REFS_CKPT_FLAGS_OFF, 0x2);
}

static void ed_root_type(u8 *c)
{
	c[0x118 + REFS_REF_CSUM_TYPE_OFF] = 0;
}

static void ckpt_parse_refusals(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_none), 0);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l37, ed_none), 0);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_sig),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_hdr_clock),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_self_lcn),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_ref_size),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_root_count),
			-EOPNOTSUPP);
	/* checkpoint version differs from the VBR (upgraded volume, Q-003) */
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_minor), -EOPNOTSUPP);
	/* payload before the root list end or outside (F-CKPT-023) */
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l37, ed_payload_early),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l37, ed_payload_out),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l37, ed_no_payload), 0);
	/* root offsets (F-CKPT-021) */
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l37, ed_direct_misaligned),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l37, ed_direct_in_list),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l37, ed_direct_out),
			-REFS_EFSCORRUPTED);
	/* indirect list only from 3.11 (F-CKPT-022) */
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l37, ed_indirect_on_37),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_indirect_in_array),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_indirect_short),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_indirect_out),
			-REFS_EFSCORRUPTED);
	/* a 3.14 list read as direct: offsets point into the list area */
	KUNIT_EXPECT_NE(test, parse_edited(test, &l314, ed_direct_on_314), 0);
	KUNIT_EXPECT_EQ(test, parse_edited(test, &l314, ed_root_type),
			-EOPNOTSUPP);
}

static struct kunit_case refs_ckpt_test_cases[] = {
	KUNIT_CASE(ckpt_valid_layouts),
	KUNIT_CASE(ckpt_choice),
	KUNIT_CASE(ckpt_older),
	KUNIT_CASE(ckpt_clean_mark),
	KUNIT_CASE(ckpt_parse_refusals),
	{}
};

static struct kunit_suite refs_ckpt_test_suite = {
	.name = "refs_ckpt",
	.test_cases = refs_ckpt_test_cases,
};

kunit_test_suite(refs_ckpt_test_suite);
