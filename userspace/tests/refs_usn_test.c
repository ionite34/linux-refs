// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_usn_test.c - KUnit-style tests of the change journal records
 * (release 1.5 F4, spec 027): the public USN_RECORD_V2/V3 layouts, the
 * walk over the journal stream with and without a known end (F-USN-004:
 * old pages of other tables after the next USN), the wrap (F-USN-005),
 * reason names. Records are
 * built here with invented names. Userspace only.
 */
#include <stdlib.h>
#include <string.h>

#include <kunit/test.h>

#include "refs_le.h"
#include "refs_usn.h"

#define PAGE	4096

static void w16(u8 *p, u16 v)
{
	p[0] = (u8)v;
	p[1] = (u8)(v >> 8);
}

static void w32(u8 *p, u32 v)
{
	w16(p, (u16)v);
	w16(p + 2, (u16)(v >> 16));
}

static void w64(u8 *p, u64 v)
{
	w32(p, (u32)v);
	w32(p + 4, (u32)(v >> 32));
}

/* A version 3 record with an ASCII name at @buf; returns its length */
static u32 put_v3(u8 *buf, u64 usn, u32 reason, const char *name)
{
	u32 n = (u32)strlen(name), len = (0x4C + 2 * n + 7) & ~7U, i;

	memset(buf, 0, len);
	w32(buf, len);
	w16(buf + 4, 3);
	w64(buf + 0x08, 5);		/* file number */
	w64(buf + 0x10, 0x701);	/* its directory */
	w64(buf + 0x20, 0x600);	/* parent: the root */
	w64(buf + 0x28, usn);
	w64(buf + 0x30, 134401689378982939ULL);
	w32(buf + 0x38, reason);
	w32(buf + 0x44, 0x20);
	w16(buf + 0x48, (u16)(2 * n));
	w16(buf + 0x4A, 0x4C);
	for (i = 0; i < n; i++)
		buf[0x4C + 2 * i] = (u8)name[i];
	return len;
}

static u32 put_v2(u8 *buf, u64 usn, const char *name)
{
	u32 n = (u32)strlen(name), len = (0x3C + 2 * n + 7) & ~7U, i;

	memset(buf, 0, len);
	w32(buf, len);
	w16(buf + 4, 2);
	w64(buf + 0x08, 0x10005);
	w64(buf + 0x10, 0x10600);
	w64(buf + 0x18, usn);
	w32(buf + 0x28, 0x100);
	w16(buf + 0x38, (u16)(2 * n));
	w16(buf + 0x3A, 0x3C);
	for (i = 0; i < n; i++)
		buf[0x3C + 2 * i] = (u8)name[i];
	return len;
}

struct seen {
	u64 usn[64];
	u32 n;
};

static int collect(void *ctx, const struct refs_usn_rec *r)
{
	struct seen *s = ctx;

	if (s->n < ARRAY_SIZE(s->usn))
		s->usn[s->n++] = r->usn;
	return 0;
}

static void usn_parse_v3(struct kunit *test)
{
	struct refs_usn_rec r;
	u8 buf[128];
	u32 len = put_v3(buf, 88, 0x80000100, "a.txt");

	KUNIT_EXPECT_EQ(test, refs_usn_parse(buf, sizeof(buf), &r), (int)len);
	KUNIT_EXPECT_EQ(test, r.major, 3);
	KUNIT_EXPECT_EQ(test, r.usn, 88);
	KUNIT_EXPECT_EQ(test, r.reason, 0x80000100);
	KUNIT_EXPECT_EQ(test, r.attributes, 0x20);
	KUNIT_EXPECT_EQ(test, r.name_units, 5);
	KUNIT_EXPECT_EQ(test, refs_le64(r.file + 8), 0x701);
	KUNIT_EXPECT_EQ(test, refs_le64(r.parent + 8), 0x600);
	KUNIT_EXPECT_EQ(test, r.name[0], 'a');
	/* the record does not fit the bytes left */
	KUNIT_EXPECT_EQ(test, refs_usn_parse(buf, len - 8, &r), -EINVAL);
	/* name outside the record */
	w16(buf + 0x4A, (u16)len);
	KUNIT_EXPECT_EQ(test, refs_usn_parse(buf, sizeof(buf), &r), -EINVAL);
	/* a length that is not a multiple of 8 */
	put_v3(buf, 88, 0x100, "a.txt");
	w32(buf, len - 4);
	KUNIT_EXPECT_EQ(test, refs_usn_parse(buf, sizeof(buf), &r), -EINVAL);
	/* an unknown version */
	put_v3(buf, 88, 0x100, "a.txt");
	w16(buf + 4, 7);
	KUNIT_EXPECT_EQ(test, refs_usn_parse(buf, sizeof(buf), &r), -EINVAL);
	/* zero padding */
	memset(buf, 0, sizeof(buf));
	KUNIT_EXPECT_EQ(test, refs_usn_parse(buf, sizeof(buf), &r), 0);
}

static void usn_parse_v2(struct kunit *test)
{
	struct refs_usn_rec r;
	u8 buf[128];
	u32 len = put_v2(buf, 16, "b");

	KUNIT_EXPECT_EQ(test, refs_usn_parse(buf, sizeof(buf), &r), (int)len);
	KUNIT_EXPECT_EQ(test, r.major, 2);
	KUNIT_EXPECT_EQ(test, r.usn, 16);
	KUNIT_EXPECT_EQ(test, refs_le64(r.parent), 0x10600);
	KUNIT_EXPECT_EQ(test, r.name_units, 1);
}

/*
 * Two pages of records (the first padded at its end), then an old B+ tree
 * page (F-USN-004: the stream after the next USN is not clean).
 */
static u8 *make_stream(u64 *end, u32 *nrec)
{
	u8 *buf = calloc(1, 3 * PAGE);
	u32 off = 0, n = 0;

	if (!buf)
		return NULL;
	while (off + 0x60 <= PAGE - 0x200) {
		off += put_v3(buf + off, off, 0x100, "file");
		n++;
	}
	off = PAGE;
	while (off < PAGE + 0x400) {
		off += put_v3(buf + off, off, 0x2, "file");
		n++;
	}
	memcpy(buf + 2 * PAGE, "MSB+", 4);
	w32(buf + 2 * PAGE + 4, 2);
	*end = off;
	*nrec = n;
	return buf;
}

static void usn_iter_known_end(struct kunit *test)
{
	struct seen s = { 0 };
	u32 nrec;
	u64 end, next;
	u8 *buf = make_stream(&end, &nrec);

	KUNIT_ASSERT_NOT_NULL(test, buf);
	KUNIT_EXPECT_EQ(test, refs_usn_iter(buf, 3 * PAGE, 0, end, collect,
					    &s, &next), 1);
	KUNIT_EXPECT_EQ(test, s.n, nrec > 64 ? 64 : nrec);
	KUNIT_EXPECT_EQ(test, next, end);
	KUNIT_EXPECT_EQ(test, s.usn[0], 0);
	free(buf);
}

static void usn_iter_unknown_end(struct kunit *test)
{
	struct seen s = { 0 };
	u32 nrec;
	u64 end, next;
	u8 *buf = make_stream(&end, &nrec);

	KUNIT_ASSERT_NOT_NULL(test, buf);
	/* the walk stops at the padding after the second page's records */
	KUNIT_EXPECT_EQ(test, refs_usn_iter(buf, 3 * PAGE, 0, U64_MAX,
					    collect, &s, &next), 1);
	KUNIT_EXPECT_EQ(test, next, end);
	/* records straight up to the old page: it ends the walk */
	memset(buf + end, 0xEE, 2 * PAGE - end);
	s.n = 0;
	KUNIT_EXPECT_EQ(test, refs_usn_iter(buf, 3 * PAGE, 0, U64_MAX,
					    collect, &s, &next), 1);
	KUNIT_EXPECT_EQ(test, next, end);
	free(buf);
}

static void usn_iter_bad_before_end(struct kunit *test)
{
	struct seen s = { 0 };
	u32 nrec;
	u64 end, next;
	u8 *buf = make_stream(&end, &nrec);

	KUNIT_ASSERT_NOT_NULL(test, buf);
	/* a record whose USN is not its offset, before the known end */
	w64(buf + PAGE + 0x28, 12345);
	KUNIT_EXPECT_EQ(test, refs_usn_iter(buf, 3 * PAGE, 0, end, collect,
					    &s, &next), -EINVAL);
	KUNIT_EXPECT_GT(test, s.n, 0);
	KUNIT_EXPECT_LE(test, next, PAGE);
	free(buf);
}

static void usn_iter_base(struct kunit *test)
{
	struct seen s = { 0 };
	u8 buf[PAGE] = { 0 };
	u64 next;
	u32 len = put_v3(buf, 2 * PAGE, 0x100, "c");

	/* a stretch that starts later in the stream */
	KUNIT_EXPECT_EQ(test, refs_usn_iter(buf, PAGE, 2 * PAGE, 2 * PAGE + len,
					    collect, &s, &next), 1);
	KUNIT_EXPECT_EQ(test, s.n, 1);
	KUNIT_EXPECT_EQ(test, next, 2 * PAGE + len);
	/* the whole stretch below the end: 0, go on with the next one */
	s.n = 0;
	KUNIT_EXPECT_EQ(test, refs_usn_iter(buf, PAGE, 2 * PAGE, 4 * PAGE,
					    collect, &s, &next), 0);
	KUNIT_EXPECT_EQ(test, next, 2 * PAGE + len);
}

/* A stretch that starts inside a page (First USN not on a page) */
static void usn_iter_unaligned(struct kunit *test)
{
	struct seen s = { 0 };
	u8 *buf = calloc(1, 2 * PAGE);
	u64 base = 5 * PAGE + 0x800, next;
	u32 a, b;

	KUNIT_ASSERT_NOT_NULL(test, buf);
	a = put_v3(buf, base, 0x100, "d");
	b = put_v3(buf + PAGE - 0x800, 6 * PAGE, 0x100, "e");
	KUNIT_EXPECT_EQ(test, refs_usn_iter(buf, PAGE - 0x800 + b, base,
					    6 * PAGE + b, collect, &s, &next),
			0);	/* the stretch ends at the end: all of it read */
	KUNIT_EXPECT_EQ(test, s.n, 2);
	KUNIT_EXPECT_EQ(test, s.usn[0], base);
	KUNIT_EXPECT_EQ(test, s.usn[1], 6 * PAGE);
	KUNIT_EXPECT_EQ(test, next, 6 * PAGE + b);
	(void)a;
	free(buf);
}

/* F-USN-005, with the payloads of EXP-156 and edge cases */
static void usn_segments(struct kunit *test)
{
	const u64 size = 0x2000000;
	const u64 none[4] = { 0, 0x2D40, 0, 0 };
	const u64 wrap1[4] = { 0x1015000, 0x3014940, 0x2000000, 0x2000000 };
	const u64 wrap2[4] = { 0x4029000, 0x60286D0, 0x6000000, 0x2000000 };
	const u64 empty[4] = { 0, 0, 0, 0 };
	const u64 past[4] = { 0, size + 8, 0, 0 };
	const u64 odd[4] = { 0, 0x100, 0x1001, 0x2000 };
	struct refs_usn_seg g[2];
	u32 n;

	KUNIT_EXPECT_EQ(test, refs_usn_segments(none, size, g, &n), 0);
	KUNIT_EXPECT_EQ(test, n, 1);
	KUNIT_EXPECT_EQ(test, g[0].off, 0);
	KUNIT_EXPECT_EQ(test, g[0].stop, 0x2D40);
	KUNIT_EXPECT_EQ(test, g[0].delta, 0);

	KUNIT_EXPECT_EQ(test, refs_usn_segments(wrap1, size, g, &n), 0);
	KUNIT_EXPECT_EQ(test, n, 2);
	KUNIT_EXPECT_EQ(test, g[0].off, 0x1015000);
	KUNIT_EXPECT_EQ(test, g[0].stop, 0x2000000);
	KUNIT_EXPECT_EQ(test, g[0].off + g[0].delta, 0x1015000);
	KUNIT_EXPECT_EQ(test, g[1].off, 0);
	KUNIT_EXPECT_EQ(test, g[1].stop, 0x1014940);
	KUNIT_EXPECT_EQ(test, g[1].delta, 0x2000000);

	KUNIT_EXPECT_EQ(test, refs_usn_segments(wrap2, size, g, &n), 0);
	KUNIT_EXPECT_EQ(test, n, 2);
	KUNIT_EXPECT_EQ(test, g[0].off, 0x29000);
	KUNIT_EXPECT_EQ(test, g[0].stop, 0x2000000);
	KUNIT_EXPECT_EQ(test, g[0].off + g[0].delta, 0x4029000);
	KUNIT_EXPECT_EQ(test, g[1].off, 0);
	KUNIT_EXPECT_EQ(test, g[1].stop, 0x286D0);

	KUNIT_EXPECT_EQ(test, refs_usn_segments(empty, size, g, &n), 0);
	KUNIT_EXPECT_EQ(test, n, 0);
	KUNIT_EXPECT_EQ(test, refs_usn_segments(past, size, g, &n), -EINVAL);
	KUNIT_EXPECT_EQ(test, refs_usn_segments(odd, size, g, &n), -EINVAL);
}

static void usn_reason_names(struct kunit *test)
{
	char out[128];

	refs_usn_reasons(0x80000102, out, sizeof(out));
	KUNIT_EXPECT_EQ(test, strcmp(out, "data_extend|file_create|close"), 0);
	refs_usn_reasons(0x02000000, out, sizeof(out));
	KUNIT_EXPECT_EQ(test, strcmp(out, "0x2000000"), 0);
	refs_usn_reasons(0, out, sizeof(out));
	KUNIT_EXPECT_EQ(test, strcmp(out, ""), 0);
	refs_usn_reasons(0x80000102, out, 8);
	KUNIT_EXPECT_EQ(test, strlen(out), 7);
}

static struct kunit_case refs_usn_test_cases[] = {
	KUNIT_CASE(usn_parse_v3),
	KUNIT_CASE(usn_parse_v2),
	KUNIT_CASE(usn_iter_known_end),
	KUNIT_CASE(usn_iter_unknown_end),
	KUNIT_CASE(usn_iter_bad_before_end),
	KUNIT_CASE(usn_iter_base),
	KUNIT_CASE(usn_iter_unaligned),
	KUNIT_CASE(usn_segments),
	KUNIT_CASE(usn_reason_names),
	{}
};

static struct kunit_suite refs_usn_test_suite = {
	.name = "refs_usn",
	.test_cases = refs_usn_test_cases,
};

kunit_test_suite(refs_usn_test_suite);
