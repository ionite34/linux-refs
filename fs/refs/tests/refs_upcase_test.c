// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_upcase_test.c - KUnit tests for the upcase table and name equality
 * (F-NS-007, F-NS-023, F-OBJ-013; spec 004 FR-031, FR-032, T003, T004).
 * The table and the names are invented.
 */
#include <kunit/test.h>

#include "../refs_le.h"
#include "../refs_upcase.h"
#include "../refs_util.h"
#include "refs_build.h"

/* Namespace layouts: 4 KiB volumes need room for containers 4 and 5 */
static struct refs_bparams ns_layout(unsigned int i)
{
	struct refs_bparams bp = rb_layouts[i];

	if (bp.cluster_size == 4096)
		bp.clusters = RB_BIG_CLUSTERS;
	return bp;
}

static int load(const struct refs_bparams *bp, int f7, int f8, u16 **map)
{
	struct rb_vol_opts o = { .nobj = 3, .per_leaf = 8, .ns = true,
				 .uc_fault = f7, .uc_fault2 = f8 };
	struct refs_volume *vol = NULL;
	struct refs_dev *dev = NULL;
	int ret;

	*map = NULL;
	ret = rb_volume_ex_dev(bp, &o, &dev);
	if (!ret)
		ret = refs_volume_open(dev, NULL, &vol);
	if (!ret)
		ret = refs_upcase_load(vol, map);
	refs_volume_close(vol);
	refs_dev_put(dev);
	return ret;
}

static void upcase_load_layouts(struct kunit *test)
{
	unsigned int i;

	for (i = 0; i < RB_NLAYOUTS; i++) {
		struct refs_bparams bp = ns_layout(i);
		u16 *map;

		KUNIT_ASSERT_EQ(test, load(&bp, RB_UC_OK, RB_UC_OK, &map), 0);
		KUNIT_EXPECT_EQ(test, map['a'], 'A');
		KUNIT_EXPECT_EQ(test, map['z'], 'Z');
		KUNIT_EXPECT_EQ(test, map['A'], 'A');
		KUNIT_EXPECT_EQ(test, map['0'], '0');
		KUNIT_EXPECT_EQ(test, map[0xE9], 0xC9);		/* e acute */
		KUNIT_EXPECT_EQ(test, map[0xF7], 0xF7);		/* division sign */
		KUNIT_EXPECT_EQ(test, map[0x3C3], 0x3A3);	/* sigma */
		KUNIT_EXPECT_EQ(test, map[0x3C2], 0x3C2);	/* final sigma */
		KUNIT_EXPECT_EQ(test, map[0xFFFF], 0xFFFF);
		refs_upcase_free(map);
	}
}

/* Every defect in 0x7 falls back to 0x8; in both copies it fails */
static void upcase_refusals(struct kunit *test)
{
	static const int faults[] = { RB_UC_GAP, RB_UC_TEXT, RB_UC_COUNT,
				      RB_UC_SHORT, RB_UC_EXTRA, RB_UC_ASCII,
				      RB_UC_SURR, RB_UC_IDEM, RB_UC_THREE,
				      RB_UC_TO_ASCII };
	struct refs_bparams bp = ns_layout(2);
	unsigned int i;
	u16 *map;

	for (i = 0; i < ARRAY_SIZE(faults); i++) {
		KUNIT_EXPECT_EQ_MSG(test, load(&bp, faults[i], RB_UC_OK, &map), 0,
				    "fault %d", faults[i]);
		if (map)
			KUNIT_EXPECT_EQ(test, map['q'], 'Q');
		refs_upcase_free(map);
		KUNIT_EXPECT_EQ_MSG(test, load(&bp, faults[i], faults[i], &map),
				    -REFS_EFSCORRUPTED, "fault %d", faults[i]);
		KUNIT_EXPECT_NULL(test, map);
	}
}

/* UTF-16LE bytes of an ASCII or 16-bit string */
static u16 put_name(u8 *buf, const u16 *units, u16 n)
{
	u16 i;

	for (i = 0; i < n; i++)
		rb_put16(buf + 2 * i, units[i]);
	return n;
}

static void name_equality(struct kunit *test)
{
	static const u16 readme[] = { 'R', 'e', 'a', 'd', 'm', 'e' };
	static const u16 README[] = { 'R', 'E', 'A', 'D', 'M', 'E' };
	static const u16 readm[] = { 'r', 'e', 'a', 'd', 'm' };
	static const u16 cafe[] = { 'c', 'a', 'f', 0xE9 };
	static const u16 CAFE[] = { 'C', 'A', 'F', 0xC9 };
	static const u16 sig1[] = { 0x3C2 };
	static const u16 sig2[] = { 0x3A3 };
	static const u16 surr[] = { 0xD83D, 0xDE00 };
	u16 *map = kunit_kzalloc(test, 2 * REFS_UPCASE_ENTRIES, GFP_KERNEL);
	u8 a[32], b[32];
	u16 la, lb;

	KUNIT_ASSERT_NOT_NULL(test, map);
	rb_upcase_map(map);

	la = put_name(a, readme, 6);
	lb = put_name(b, README, 6);
	KUNIT_EXPECT_TRUE(test, refs_name_eq_nocase(map, a, la, b, lb));
	KUNIT_EXPECT_FALSE(test, refs_name_eq_exact(a, la, b, lb));
	KUNIT_EXPECT_TRUE(test, refs_name_eq_exact(a, la, a, la));
	/* a prefix is not equal */
	lb = put_name(b, readm, 5);
	KUNIT_EXPECT_FALSE(test, refs_name_eq_nocase(map, a, la, b, lb));
	KUNIT_EXPECT_FALSE(test, refs_name_eq_exact(a, la, b, lb));
	/* non-ASCII through the table */
	la = put_name(a, cafe, 4);
	lb = put_name(b, CAFE, 4);
	KUNIT_EXPECT_TRUE(test, refs_name_eq_nocase(map, a, la, b, lb));
	/* only what the table maps: final sigma stays itself */
	la = put_name(a, sig1, 1);
	lb = put_name(b, sig2, 1);
	KUNIT_EXPECT_FALSE(test, refs_name_eq_nocase(map, a, la, b, lb));
	/* surrogate pairs compare unit by unit */
	la = put_name(a, surr, 2);
	KUNIT_EXPECT_TRUE(test, refs_name_eq_nocase(map, a, la, a, la));
	/* empty names */
	KUNIT_EXPECT_TRUE(test, refs_name_eq_nocase(map, a, 0, b, 0));
	KUNIT_EXPECT_TRUE(test, refs_name_eq_exact(a, 0, b, 0));
}

static struct kunit_case refs_upcase_test_cases[] = {
	KUNIT_CASE(upcase_load_layouts),
	KUNIT_CASE(upcase_refusals),
	KUNIT_CASE(name_equality),
	{}
};

static struct kunit_suite refs_upcase_test_suite = {
	.name = "refs_upcase",
	.test_cases = refs_upcase_test_cases,
};

kunit_test_suite(refs_upcase_test_suite);
