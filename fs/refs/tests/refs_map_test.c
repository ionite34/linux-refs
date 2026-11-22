// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_map_test.c - KUnit tests of the Linux mapping rules (spec 009
 * T001): names Linux can show, the xattr names of streams, and the
 * Windows attribute xattrs as ntfs3 offers them. The stream listing and
 * its filter are tested in refs_stream_test.c, beside its fixtures.
 */
#include <kunit/test.h>

#include "../refs_map.h"

static void map_names(struct kunit *test)
{
	char longest[256];

	KUNIT_EXPECT_TRUE(test, refs_map_name_ok("Zone.Identifier", 15));
	KUNIT_EXPECT_TRUE(test, refs_map_name_ok("...", 3));
	KUNIT_EXPECT_TRUE(test, refs_map_name_ok("a\\\\b", 4));
	KUNIT_EXPECT_FALSE(test, refs_map_name_ok("", 0));
	KUNIT_EXPECT_FALSE(test, refs_map_name_ok(".", 1));
	KUNIT_EXPECT_FALSE(test, refs_map_name_ok("..", 2));
	KUNIT_EXPECT_FALSE(test, refs_map_name_ok("a/b", 3));
	KUNIT_EXPECT_FALSE(test, refs_map_name_ok("a\0b", 3));
	memset(longest, 'a', sizeof(longest));
	KUNIT_EXPECT_TRUE(test, refs_map_name_ok(longest, 255));
	KUNIT_EXPECT_FALSE(test, refs_map_name_ok(longest, 256));
}

static void map_xattr_names(struct kunit *test)
{
	char name[251], out[260];

	KUNIT_EXPECT_EQ(test, refs_map_xattr_name("note", 4, out, sizeof(out)),
			9);
	KUNIT_EXPECT_EQ(test, strcmp(out, "user.note"), 0);
	/* 5 + 250 = 255 fits, 5 + 251 does not (XATTR_NAME_MAX) */
	memset(name, 'b', sizeof(name));
	KUNIT_EXPECT_EQ(test, refs_map_xattr_name(name, 250, out, sizeof(out)),
			255);
	KUNIT_EXPECT_EQ(test, out[255], 0);
	KUNIT_EXPECT_EQ(test, refs_map_xattr_name(name, 251, out, sizeof(out)),
			-ENAMETOOLONG);
	/* the caller's buffer is a limit too */
	KUNIT_EXPECT_EQ(test, refs_map_xattr_name("note", 4, out, 9),
			-ENAMETOOLONG);
}

static void map_attribs(struct kunit *test)
{
	u8 v[4];
	u32 n;

	KUNIT_EXPECT_EQ(test, refs_map_attrib_of("system.dos_attrib"),
			REFS_MAP_DOS);
	KUNIT_EXPECT_EQ(test, refs_map_attrib_of("system.ntfs_attrib"),
			REFS_MAP_NTFS);
	KUNIT_EXPECT_EQ(test, refs_map_attrib_of("system.ntfs_attrib_be"),
			REFS_MAP_NTFS_BE);
	KUNIT_EXPECT_EQ(test, refs_map_attrib_of("system.ntfs_security"),
			-ENODATA);
	KUNIT_EXPECT_EQ(test, refs_map_attrib_of("user.dos_attrib"), -ENODATA);

	/* archive + hidden + sparse (0x200) + integrity (0x8000) */
	KUNIT_EXPECT_EQ(test, refs_map_attrib(0x8222, REFS_MAP_DOS, v), 1U);
	KUNIT_EXPECT_EQ(test, v[0], 0x22);
	KUNIT_EXPECT_EQ(test, refs_map_attrib(0x8222, REFS_MAP_NTFS, v), 4U);
	memcpy(&n, v, 4);
	KUNIT_EXPECT_EQ(test, n, 0x8222U);
	KUNIT_EXPECT_EQ(test, refs_map_attrib(0x8222, REFS_MAP_NTFS_BE, v), 4U);
	KUNIT_EXPECT_EQ(test, v[0], 0);
	KUNIT_EXPECT_EQ(test, v[1], 0);
	KUNIT_EXPECT_EQ(test, v[2], 0x82);
	KUNIT_EXPECT_EQ(test, v[3], 0x22);
}

static struct kunit_case refs_map_cases[] = {
	KUNIT_CASE(map_names),
	KUNIT_CASE(map_xattr_names),
	KUNIT_CASE(map_attribs),
	{}
};

static struct kunit_suite refs_map_suite = {
	.name = "refs_map",
	.test_cases = refs_map_cases,
};

kunit_test_suite(refs_map_suite);
