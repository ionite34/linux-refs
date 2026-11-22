// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_util_test.c - KUnit tests for the range check every parser uses and
 * for relations between the on-disk constants of refs_format.h.
 */
#include <kunit/test.h>

#include "../refs_format.h"
#include "../refs_util.h"

static void in_bounds_edges(struct kunit *test)
{
	KUNIT_EXPECT_TRUE(test, refs_in_bounds(16, 0, 16));
	KUNIT_EXPECT_TRUE(test, refs_in_bounds(16, 8, 8));
	KUNIT_EXPECT_TRUE(test, refs_in_bounds(16, 16, 0));
	KUNIT_EXPECT_TRUE(test, refs_in_bounds(0, 0, 0));
	KUNIT_EXPECT_FALSE(test, refs_in_bounds(16, 8, 9));
	KUNIT_EXPECT_FALSE(test, refs_in_bounds(16, 17, 0));
	KUNIT_EXPECT_FALSE(test, refs_in_bounds(0, 0, 1));
}

static void in_bounds_overflow(struct kunit *test)
{
	KUNIT_EXPECT_FALSE(test, refs_in_bounds(U64_MAX, U64_MAX, 1));
	KUNIT_EXPECT_FALSE(test, refs_in_bounds(U64_MAX, 1, U64_MAX));
	KUNIT_EXPECT_FALSE(test, refs_in_bounds(16, U64_MAX - 3, 8));
	KUNIT_EXPECT_TRUE(test, refs_in_bounds(U64_MAX, U64_MAX - 1, 1));
}

/* Relations the facts imply between constants of refs_format.h. */
static void format_constants(struct kunit *test)
{
	/* the digest sits 8 bytes into the checksum blob (F-CSUM-005) */
	KUNIT_EXPECT_EQ(test, REFS_REF_DIGEST_OFF,
			REFS_REF_BLOB_OFF + REFS_REF_DIGEST_POS);
	/* the four LCNs fill the reference up to the blob (F-CSUM-002) */
	KUNIT_EXPECT_EQ(test, REFS_REF_LCN_OFF + REFS_REF_LCNS * 8,
			REFS_REF_BLOB_OFF);
	/* a reference holds the 8-byte CRC-64 digest (F-CSUM-008) */
	KUNIT_EXPECT_EQ(test, REFS_REF_DIGEST_OFF + 8, REFS_REF_SIZE_SMALL);
	/* the self LCNs fill the header up to the table ID (F-BTREE-007) */
	KUNIT_EXPECT_EQ(test, REFS_HDR_SELF_LCN_OFF + REFS_REF_LCNS * 8,
			REFS_HDR_TABLE_HI_OFF);
	/* a non-root index header follows the 8-byte pointer (F-BTREE-014) */
	KUNIT_EXPECT_EQ(test, REFS_PAGE_IHDR_PTR_OFF + REFS_PAGE_NONROOT_IHDR_PTR,
			0x58);
	KUNIT_EXPECT_EQ(test, sizeof(REFS_VBR_FSNAME) - 1, REFS_VBR_FSNAME_LEN);
	KUNIT_EXPECT_EQ(test, sizeof(REFS_CONT_KEY_TAIL) - 1,
			REFS_CONT_KEY_LEN - 8);
}

static struct kunit_case refs_util_test_cases[] = {
	KUNIT_CASE(in_bounds_edges),
	KUNIT_CASE(in_bounds_overflow),
	KUNIT_CASE(format_constants),
	{}
};

static struct kunit_suite refs_util_test_suite = {
	.name = "refs_util",
	.test_cases = refs_util_test_cases,
};

kunit_test_suite(refs_util_test_suite);
