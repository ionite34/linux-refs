// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_crc_test.c - KUnit tests for CRC-32C and CRC-64/NVME (F-CSUM-009,
 * F-CSUM-010): published check values, the environment's implementation
 * against the table code, and checksums computed in pieces. Test data is
 * generated.
 */
#include <kunit/test.h>

#include "../refs_crc.h"

#define BUF_LEN 4099

static const char check_input[] = "123456789";

/* deterministic filler, no meaning */
static void fill(u8 *buf, size_t len)
{
	u32 x = 0x12345678;
	size_t i;

	for (i = 0; i < len; i++) {
		x = x * 1103515245U + 12345U;
		buf[i] = x >> 24;
	}
}

static void crc32c_check_value(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, refs_crc32c(check_input, 9), 0xE3069283U);
	KUNIT_EXPECT_EQ(test, ~refs_crc32c_generic(~0U, check_input, 9),
			0xE3069283U);
}

static void crc64_check_value(struct kunit *test)
{
	KUNIT_EXPECT_TRUE(test, refs_crc64_nvme(check_input, 9) ==
			  0xAE8B14860A799888ULL);
	KUNIT_EXPECT_TRUE(test, ~refs_crc64_generic(~0ULL, check_input, 9) ==
			  0xAE8B14860A799888ULL);
}

static void crc_empty_input(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, refs_crc32c(check_input, 0), 0U);
	KUNIT_EXPECT_TRUE(test, refs_crc64_nvme(check_input, 0) == 0ULL);
}

/* The environment's code (kernel library or table) equals the table code. */
static void crc_env_matches_generic(struct kunit *test)
{
	u8 *buf = kunit_kzalloc(test, BUF_LEN, GFP_KERNEL);

	KUNIT_ASSERT_NOT_NULL(test, buf);
	fill(buf, BUF_LEN);
	KUNIT_EXPECT_EQ(test, refs_crc32c_update(~0U, buf, BUF_LEN),
			refs_crc32c_generic(~0U, buf, BUF_LEN));
	KUNIT_EXPECT_TRUE(test, refs_crc64_update(~0ULL, buf, BUF_LEN) ==
			  refs_crc64_generic(~0ULL, buf, BUF_LEN));
}

/* Computing in pieces of odd sizes gives the same result as in one go. */
static void crc_in_pieces(struct kunit *test)
{
	static const size_t steps[] = { 1, 3, 7, 64, 511, 1000 };
	u8 *buf = kunit_kzalloc(test, BUF_LEN, GFP_KERNEL);
	size_t off = 0, i = 0;
	u32 c32 = ~0U;
	u64 c64 = ~0ULL;

	KUNIT_ASSERT_NOT_NULL(test, buf);
	fill(buf, BUF_LEN);
	while (off < BUF_LEN) {
		size_t n = steps[i++ % ARRAY_SIZE(steps)];

		if (n > BUF_LEN - off)
			n = BUF_LEN - off;
		c32 = refs_crc32c_update(c32, buf + off, n);
		c64 = refs_crc64_update(c64, buf + off, n);
		off += n;
	}
	KUNIT_EXPECT_EQ(test, ~c32, refs_crc32c(buf, BUF_LEN));
	KUNIT_EXPECT_TRUE(test, ~c64 == refs_crc64_nvme(buf, BUF_LEN));
}

static struct kunit_case refs_crc_test_cases[] = {
	KUNIT_CASE(crc32c_check_value),
	KUNIT_CASE(crc64_check_value),
	KUNIT_CASE(crc_empty_input),
	KUNIT_CASE(crc_env_matches_generic),
	KUNIT_CASE(crc_in_pieces),
	{}
};

static struct kunit_suite refs_crc_test_suite = {
	.name = "refs_crc",
	.test_cases = refs_crc_test_cases,
};

kunit_test_suite(refs_crc_test_suite);
