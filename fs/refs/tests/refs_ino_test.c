// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_ino_test.c - KUnit tests of the kernel driver's inode numbers (spec
 * 010 T007): computed numbers where the file IDs fit, per-mount numbers
 * from a table otherwise (no collisions, stable while mounted). Kernel
 * only (the table lives in the VFS layer); synthetic IDs, as no lab volume
 * has IDs that large.
 */
#include <kunit/test.h>

#include "../refs_fs.h"

static struct refs_entry ent(bool dir, u64 dir_id, u64 file_number)
{
	struct refs_entry e = {};

	e.is_dir = dir;
	e.dir_id = dir_id;
	e.file_number = file_number;
	return e;
}

static void ino_computed(struct kunit *test)
{
	struct refs_sb_info *sbi = kunit_kzalloc(test, sizeof(*sbi), GFP_KERNEL);
	struct refs_entry e;

	KUNIT_ASSERT_NOT_NULL(test, sbi);
	e = ent(true, 0x701, 0);
	KUNIT_EXPECT_EQ(test, refs_ino_of(sbi, &e), 0x701ULL);
	e = ent(false, 0x701, 5);
	KUNIT_EXPECT_EQ(test, refs_ino_of(sbi, &e),
			BIT_ULL(63) | 0x701ULL << 32 | 5);
	e = ent(false, BIT_ULL(31) - 1, U32_MAX);
	KUNIT_EXPECT_EQ(test, refs_ino_of(sbi, &e),
			BIT_ULL(63) | (BIT_ULL(31) - 1) << 32 | U32_MAX);
	KUNIT_EXPECT_TRUE(test, RB_EMPTY_ROOT(&sbi->ino_map));	/* no table */
}

static void ino_mapped(struct kunit *test)
{
	struct refs_sb_info *sbi = kunit_kzalloc(test, sizeof(*sbi), GFP_KERNEL);
	struct refs_entry a = ent(false, BIT_ULL(40), 5);
	struct refs_entry b = ent(false, BIT_ULL(40), 6);
	struct refs_entry c = ent(false, 0x701, BIT_ULL(33));
	struct refs_entry d = ent(true, BIT_ULL(60), 0);
	struct refs_entry d2 = ent(false, BIT_ULL(60), 0);
	struct refs_entry e2 = ent(false, BIT_ULL(60), U64_MAX);
	u64 ia, ib, ic, id, id2, ie2;

	KUNIT_ASSERT_NOT_NULL(test, sbi);
	ia = refs_ino_of(sbi, &a);
	ib = refs_ino_of(sbi, &b);
	ic = refs_ino_of(sbi, &c);
	id = refs_ino_of(sbi, &d);
	/* files with the directory's ID and file number 0 or the largest */
	id2 = refs_ino_of(sbi, &d2);
	ie2 = refs_ino_of(sbi, &e2);
	/* every one from the table: bit 62, distinct, never 0 */
	KUNIT_EXPECT_EQ(test, ia & (BIT_ULL(63) | BIT_ULL(62) | BIT_ULL(61)),
			BIT_ULL(62));
	KUNIT_EXPECT_NE(test, ia, ib);
	KUNIT_EXPECT_NE(test, ia, ic);
	KUNIT_EXPECT_NE(test, ib, ic);
	KUNIT_EXPECT_NE(test, id, ia);
	KUNIT_EXPECT_NE(test, id, id2);
	KUNIT_EXPECT_NE(test, id, ie2);
	KUNIT_EXPECT_NE(test, id2, ie2);
	KUNIT_EXPECT_NE(test, ia, 0ULL);
	/* stable while mounted: the same ID, the same number */
	KUNIT_EXPECT_EQ(test, refs_ino_of(sbi, &a), ia);
	KUNIT_EXPECT_EQ(test, refs_ino_of(sbi, &d), id);
	KUNIT_EXPECT_EQ(test, refs_ino_of(sbi, &c), ic);
	refs_ino_map_free(sbi);
	KUNIT_EXPECT_TRUE(test, RB_EMPTY_ROOT(&sbi->ino_map));
}

static struct kunit_case refs_ino_cases[] = {
	KUNIT_CASE(ino_computed),
	KUNIT_CASE(ino_mapped),
	{}
};

static struct kunit_suite refs_ino_suite = {
	.name = "refs_ino",
	.test_cases = refs_ino_cases,
};

kunit_test_suite(refs_ino_suite);
