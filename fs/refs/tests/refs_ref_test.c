// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_ref_test.c - KUnit tests for page references and checksum checks
 * (F-CSUM-001 to F-CSUM-014, spec 003 FR-040). Test data is invented.
 */
#include <kunit/test.h>

#include "../refs_crc.h"
#include "../refs_ref.h"
#include "../refs_util.h"
#include "refs_build.h"

static const u64 lcns4[4] = { 0x100, 0x101, 0x102, 0x103 };

static void ref_parse_types(struct kunit *test)
{
	struct refs_pageref r;
	u8 buf[REFS_REF_SIZE_LARGE];

	/* CRC-32C in a 0x68-byte reference (3.4/3.7 superblock layout) */
	rb_pageref(buf, REFS_REF_SIZE_LARGE, lcns4, 1, REFS_CSUM_CRC32C,
		   0x89abcdef);
	KUNIT_ASSERT_EQ(test, refs_pageref_parse(buf, sizeof(buf),
						 REFS_REF_SIZE_LARGE, 1, &r), 0);
	KUNIT_EXPECT_EQ(test, r.lcn[0], 0x100);
	KUNIT_EXPECT_EQ(test, r.lcn[1], 0);
	KUNIT_EXPECT_EQ(test, r.csum_type, REFS_CSUM_CRC32C);
	KUNIT_EXPECT_EQ(test, r.digest_len, 4);
	KUNIT_EXPECT_EQ(test, r.digest, 0x89abcdef);

	/* CRC-64 in a 0x30-byte reference naming four clusters */
	rb_pageref(buf, REFS_REF_SIZE_SMALL, lcns4, 4, REFS_CSUM_CRC64,
		   0x0123456789abcdefULL);
	KUNIT_ASSERT_EQ(test, refs_pageref_parse(buf, REFS_REF_SIZE_SMALL,
						 REFS_REF_SIZE_SMALL, 4, &r), 0);
	KUNIT_EXPECT_EQ(test, r.lcn[3], 0x103);
	KUNIT_EXPECT_EQ(test, r.digest_len, 8);
	KUNIT_EXPECT_TRUE(test, r.digest == 0x0123456789abcdefULL);
}

static void ref_parse_refusals(struct kunit *test)
{
	struct refs_pageref r;
	u8 buf[REFS_REF_SIZE_LARGE];

	/* F-CSUM-004: types 0 and 4 are driver-only, refused */
	rb_pageref(buf, REFS_REF_SIZE_SMALL, lcns4, 1, REFS_CSUM_CRC64, 0);
	buf[REFS_REF_CSUM_TYPE_OFF] = 0;
	KUNIT_EXPECT_EQ(test, refs_pageref_parse(buf, sizeof(buf), 0x30, 1, &r),
			-EOPNOTSUPP);
	buf[REFS_REF_CSUM_TYPE_OFF] = 4;
	rb_put32(buf + REFS_REF_DIGEST_LEN_OFF, 32);
	KUNIT_EXPECT_EQ(test, refs_pageref_parse(buf, sizeof(buf), 0x68, 1, &r),
			-EOPNOTSUPP);

	/* digest length must match the type (F-CSUM-006) */
	rb_pageref(buf, REFS_REF_SIZE_SMALL, lcns4, 1, REFS_CSUM_CRC32C, 0);
	rb_put32(buf + REFS_REF_DIGEST_LEN_OFF, 8);
	KUNIT_EXPECT_EQ(test, refs_pageref_parse(buf, sizeof(buf), 0x30, 1, &r),
			-EOPNOTSUPP);

	/* digest offset 8 only (F-CSUM-005) */
	rb_pageref(buf, REFS_REF_SIZE_SMALL, lcns4, 1, REFS_CSUM_CRC64, 0);
	buf[REFS_REF_DIGEST_POS_OFF] = 0x10;
	KUNIT_EXPECT_EQ(test, refs_pageref_parse(buf, sizeof(buf), 0x30, 1, &r),
			-EOPNOTSUPP);

	/* too short for the digest, or longer than the space available */
	rb_pageref(buf, REFS_REF_SIZE_SMALL, lcns4, 1, REFS_CSUM_CRC64, 0);
	KUNIT_EXPECT_EQ(test, refs_pageref_parse(buf, sizeof(buf), 0x2c, 1, &r),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, refs_pageref_parse(buf, 0x2f, 0x30, 1, &r),
			-REFS_EFSCORRUPTED);

	/* an LCN after the page's cluster count must be zero (F-CSUM-002) */
	rb_pageref(buf, REFS_REF_SIZE_SMALL, lcns4, 2, REFS_CSUM_CRC64, 0);
	KUNIT_EXPECT_EQ(test, refs_pageref_parse(buf, sizeof(buf), 0x30, 1, &r),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_EQ(test, refs_pageref_parse(buf, sizeof(buf), 0x30, 2, &r),
			0);

	/*
	 * cluster count out of range; 0 selects the 0x18-byte 1.x form (spec
	 * 016), which a 3.x reference does not match (its +0x0B is not 8)
	 */
	KUNIT_EXPECT_EQ(test, refs_pageref_parse(buf, sizeof(buf), 0x30, 0, &r),
			-EOPNOTSUPP);
	KUNIT_EXPECT_EQ(test, refs_pageref_parse(buf, sizeof(buf), 0x30, 5, &r),
			-REFS_EFSCORRUPTED);
}

/* Referenced checksum over a whole page (F-CSUM-014), both types. */
static void ref_verify_page(struct kunit *test)
{
	struct refs_pageref r = { .csum_type = REFS_CSUM_CRC64, .digest_len = 8 };
	u8 *page = kunit_kzalloc(test, REFS_PAGE_SIZE_4K, GFP_KERNEL);
	unsigned int i;

	KUNIT_ASSERT_NOT_NULL(test, page);
	for (i = 0; i < REFS_PAGE_SIZE_4K; i++)
		page[i] = i * 7;
	r.digest = refs_crc64_nvme(page, REFS_PAGE_SIZE_4K);
	KUNIT_EXPECT_EQ(test, refs_pageref_verify(&r, page, REFS_PAGE_SIZE_4K), 0);
	page[REFS_PAGE_SIZE_4K - 1] ^= 1;
	KUNIT_EXPECT_EQ(test, refs_pageref_verify(&r, page, REFS_PAGE_SIZE_4K),
			-REFS_EFSBADCRC);

	r.csum_type = REFS_CSUM_CRC32C;
	r.digest_len = 4;
	r.digest = refs_crc32c(page, 4096);
	KUNIT_EXPECT_EQ(test, refs_pageref_verify(&r, page, 4096), 0);
	page[0] ^= 1;
	KUNIT_EXPECT_EQ(test, refs_pageref_verify(&r, page, 4096),
			-REFS_EFSBADCRC);
}

/* Self checksum with the reference zeroed (F-CSUM-013), both types. */
static void ref_self_csum(struct kunit *test)
{
	unsigned int i;

	for (i = 0; i < RB_NLAYOUTS; i++) {
		const struct refs_bparams *bp = &rb_layouts[i];
		u32 cs = bp->cluster_size, rs = rb_ref_size(bp);
		u8 *clus = kunit_kzalloc(test, cs, GFP_KERNEL);
		struct refs_pageref r;

		KUNIT_ASSERT_NOT_NULL(test, clus);
		rb_supb(clus, bp, REFS_SUPB_LCN);
		KUNIT_ASSERT_EQ(test, refs_pageref_parse(clus + 0xD0, cs - 0xD0,
							 rs, 1, &r), 0);
		KUNIT_EXPECT_EQ(test, r.csum_type, rb_self_csum_type(bp));
		KUNIT_EXPECT_EQ(test, refs_self_csum_verify(clus, cs, 0xD0, rs,
							    &r), 0);
		/* the digest is not over the block as stored */
		KUNIT_EXPECT_EQ(test, refs_pageref_verify(&r, clus, cs),
				-REFS_EFSBADCRC);
		/* reference outside the block */
		KUNIT_EXPECT_EQ(test, refs_self_csum_verify(clus, cs, cs - 8, rs,
							    &r),
				-REFS_EFSCORRUPTED);
		clus[cs - 1] ^= 0x80;
		KUNIT_EXPECT_EQ(test, refs_self_csum_verify(clus, cs, 0xD0, rs,
							    &r),
				-REFS_EFSBADCRC);
	}
}

static struct kunit_case refs_ref_test_cases[] = {
	KUNIT_CASE(ref_parse_types),
	KUNIT_CASE(ref_parse_refusals),
	KUNIT_CASE(ref_verify_page),
	KUNIT_CASE(ref_self_csum),
	{}
};

static struct kunit_suite refs_ref_test_suite = {
	.name = "refs_ref",
	.test_cases = refs_ref_test_cases,
};

kunit_test_suite(refs_ref_test_suite);
