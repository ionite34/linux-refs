// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_name_test.c - KUnit tests for the name conversions (spec 004
 * FR-060, spec 007 T003, spec 008 T001): UTF-8 to UTF-16LE, the escaped
 * display form and its inverse. Names are invented.
 */
#include <kunit/test.h>

#include "../refs_name.h"
#include "../refs_le.h"
#include "../refs_util.h"

static void utf_conversions(struct kunit *test)
{
	static const struct {
		const char *in;
		size_t units;
		u16 first;
	} ok[] = {
		{ "abc", 3, 'a' },
		{ "caf\xc3\xa9", 4, 'c' },		/* U+00E9 */
		{ "\xe2\x82\xac", 1, 0x20AC },		/* euro sign */
		{ "\xf0\x9f\x98\x80", 2, 0xD83D },	/* U+1F600, a pair */
		{ "", 0, 0 },
	};
	static const char *const bad[] = {
		"\x80", "\xc3", "\xc0\xaf", "\xe0\x80\xaf", "\xed\xa0\x80",
		"\xf4\x90\x80\x80", "\xff", "a\xe2\x82",
	};
	u8 u[32];
	char d[64];
	size_t n, i;

	for (i = 0; i < ARRAY_SIZE(ok); i++) {
		KUNIT_ASSERT_EQ(test, refs_utf8_to_utf16(ok[i].in, strlen(ok[i].in),
							 u, 16, &n), 0);
		KUNIT_EXPECT_EQ(test, n, ok[i].units);
		if (n)
			KUNIT_EXPECT_EQ(test, refs_le16(u), ok[i].first);
		/* and back: the same bytes */
		KUNIT_EXPECT_EQ(test, refs_utf16_to_display(u, n, d, sizeof(d)),
				strlen(ok[i].in));
		KUNIT_EXPECT_EQ(test, strcmp(d, ok[i].in), 0);
	}
	for (i = 0; i < ARRAY_SIZE(bad); i++)
		KUNIT_EXPECT_EQ(test, refs_utf8_to_utf16(bad[i], strlen(bad[i]), u,
							 16, &n), -EILSEQ);
	KUNIT_EXPECT_EQ(test, refs_utf8_to_utf16("abcd", 4, u, 3, &n),
			-ENAMETOOLONG);

	/* unpaired surrogates and backslashes are escaped */
	u[0] = 0x00; u[1] = 0xD8;		/* lone high surrogate */
	u[2] = 'x';  u[3] = 0;
	u[4] = 0x00; u[5] = 0xDC;		/* lone low surrogate */
	u[6] = '\\'; u[7] = 0;
	KUNIT_EXPECT_EQ(test, refs_utf16_to_display(u, 4, d, sizeof(d)), 15);
	KUNIT_EXPECT_EQ(test, strcmp(d, "\\ud800x\\udc00\\\\"), 0);
	/* a high surrogate at the end */
	KUNIT_EXPECT_EQ(test, refs_utf16_to_display(u, 1, d, sizeof(d)), 6);
	/* truncation keeps the terminator and reports the full length */
	KUNIT_EXPECT_EQ(test, refs_utf16_to_display(u, 4, d, 4), 15);
	KUNIT_EXPECT_EQ(test, strlen(d), 3);
}

/*
 * The display form back to the stored units (spec 007 T003): every display
 * form maps back to exactly its units, and nothing else is accepted
 */
/*
 * Review finding 16: the dentry hash and compare (refs_display_next()) must
 * not read a spelling the display form never produces as the character it
 * would mean, or a failed lookup of "A" caches a negative dentry equal
 * to "A". Each such spelling decodes to raw bytes (bit 31), unequal to any
 * character; the canonical forms still decode as before.
 */
static u32 first_cp(const char *s, size_t len)
{
	size_t pos = 0;
	u32 cp = 0;

	refs_display_next(s, len, &pos, &cp);
	return cp;
}

static void utf_display_next_canonical(struct kunit *test)
{
	static const char *const odd[] = {
		"\\u0041",		/* escape of a non-surrogate */
		"\\x",			/* a lone backslash */
		"\\uD800",		/* upper-case hex */
		"\\u00e9",
		"\xC1\x81",		/* overlong 'A' */
		"\xE0\x81\x81",		/* overlong, 3 bytes */
		"\xF0\x80\x81\x81",	/* overlong, 4 bytes */
		"\xED\xA0\x80",		/* a surrogate in UTF-8 */
		"\xF4\x90\x80\x80",	/* above U+10FFFF */
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(odd); i++)
		KUNIT_EXPECT_EQ_MSG(test,
				    !!(first_cp(odd[i], strlen(odd[i])) & 0x80000000U),
				    1, "spelling %u", i);
	KUNIT_EXPECT_EQ(test, first_cp("A", 1), 'A');
	KUNIT_EXPECT_EQ(test, first_cp("\xC3\xA9", 2), 0xE9);
	KUNIT_EXPECT_EQ(test, first_cp("\\ud800", 6), 0xD800);
	KUNIT_EXPECT_EQ(test, first_cp("\\\\", 2), '\\');
	KUNIT_EXPECT_EQ(test, first_cp("\xF0\x9F\x98\x80", 4), 0x1F600);
}

static void utf_display_inverse(struct kunit *test)
{
	static const u16 names[][6] = {
		{ 'a', 'b', 'c' },
		{ 'c', 'a', 'f', 0xE9 },
		{ 0xD83D, 0xDE00, 'x' },		/* a valid pair */
		{ 0xD800, 'x', 0xDC00 },		/* lone surrogates */
		{ '\\', 'a', '\\', '\\' },
		{ 0xDBFF },
	};
	static const u8 lens[] = { 3, 4, 3, 3, 4, 1 };
	static const char *const bad[] = {
		"\\", "a\\b", "\\u12", "\\u0041", "\\uD800",
		"\\ud800\\udc00", "\\u+800", "\xff", "\\x",
	};
	u8 in[16], back[32];
	char d[64];
	size_t n, i, k;

	for (i = 0; i < ARRAY_SIZE(names); i++) {
		for (k = 0; k < lens[i]; k++) {
			in[2 * k] = names[i][k] & 0xff;
			in[2 * k + 1] = names[i][k] >> 8;
		}
		refs_utf16_to_display(in, lens[i], d, sizeof(d));
		KUNIT_EXPECT_EQ_MSG(test, refs_display_to_utf16(d, strlen(d), back,
								16, &n), 0,
				    "name %zu: %s", i, d);
		KUNIT_EXPECT_EQ(test, n, lens[i]);
		KUNIT_EXPECT_MEMEQ(test, back, in, 2 * lens[i]);
		/* too small */
		if (lens[i] > 1)
			KUNIT_EXPECT_EQ(test, refs_display_to_utf16(d, strlen(d),
								    back, lens[i] - 1,
								    &n),
					-ENAMETOOLONG);
	}
	for (i = 0; i < ARRAY_SIZE(bad); i++)
		KUNIT_EXPECT_EQ_MSG(test, refs_display_to_utf16(bad[i],
								strlen(bad[i]),
								back, 16, &n),
				    -EILSEQ, "bad %zu: %s", i, bad[i]);
}

static struct kunit_case refs_name_test_cases[] = {
	KUNIT_CASE(utf_conversions),
	KUNIT_CASE(utf_display_inverse),
	KUNIT_CASE(utf_display_next_canonical),
	{}
};

static struct kunit_suite refs_name_test_suite = {
	.name = "refs_name",
	.test_cases = refs_name_test_cases,
};

kunit_test_suite(refs_name_test_suite);
