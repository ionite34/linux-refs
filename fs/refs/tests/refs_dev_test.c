// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_dev_test.c - KUnit tests for the device layer and little-endian
 * helpers of the shared core. Runs as real KUnit in the kernel and through
 * userspace/kunit_runner.c in userspace. Test data is invented.
 */
#include <kunit/test.h>

#include "../refs_le.h"
#include "../refs_shim.h"

static const u8 sample[16] = {
	0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
	0xf0, 0xe1, 0xd2, 0xc3, 0xb4, 0xa5, 0x96, 0x87,
};

static void refs_le_loads(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, refs_le16(sample), 0x0201);
	KUNIT_EXPECT_EQ(test, refs_le32(sample), 0x04030201);
	KUNIT_EXPECT_EQ(test, refs_le64(sample), 0x0807060504030201ULL);
	/* odd alignment and high bits */
	KUNIT_EXPECT_EQ(test, refs_le16(sample + 9), 0xd2e1);
	KUNIT_EXPECT_EQ(test, refs_le32(sample + 9), 0xb4c3d2e1U);
	KUNIT_EXPECT_TRUE(test, refs_le64(sample + 8) == 0x8796a5b4c3d2e1f0ULL);
}

static void memdev_read_in_range(struct kunit *test)
{
	struct refs_dev *dev = NULL;
	u8 buf[4];

	KUNIT_ASSERT_EQ(test, refs_memdev_create(sample, sizeof(sample), &dev), 0);
	KUNIT_EXPECT_EQ(test, dev->size, sizeof(sample));
	KUNIT_EXPECT_EQ(test, refs_dev_read(dev, 4, buf, sizeof(buf)), 0);
	KUNIT_EXPECT_MEMEQ(test, buf, sample + 4, sizeof(buf));
	refs_dev_put(dev);
}

static void memdev_read_at_end(struct kunit *test)
{
	struct refs_dev *dev = NULL;
	u8 buf[4];

	KUNIT_ASSERT_EQ(test, refs_memdev_create(sample, sizeof(sample), &dev), 0);
	KUNIT_EXPECT_EQ(test, refs_dev_read(dev, 12, buf, sizeof(buf)), 0);
	KUNIT_EXPECT_MEMEQ(test, buf, sample + 12, sizeof(buf));
	refs_dev_put(dev);
}

static void memdev_read_past_end(struct kunit *test)
{
	struct refs_dev *dev = NULL;
	u8 buf[4];

	KUNIT_ASSERT_EQ(test, refs_memdev_create(sample, sizeof(sample), &dev), 0);
	KUNIT_EXPECT_EQ(test, refs_dev_read(dev, 13, buf, sizeof(buf)), -ERANGE);
	KUNIT_EXPECT_EQ(test, refs_dev_read(dev, 16, buf, 1), -ERANGE);
	KUNIT_EXPECT_EQ(test, refs_dev_read(dev, 1000, buf, 1), -ERANGE);
	refs_dev_put(dev);
}

static void memdev_read_overflow(struct kunit *test)
{
	struct refs_dev *dev = NULL;
	u8 buf[4];

	KUNIT_ASSERT_EQ(test, refs_memdev_create(sample, sizeof(sample), &dev), 0);
	KUNIT_EXPECT_EQ(test, refs_dev_read(dev, U64_MAX - 1, buf, sizeof(buf)),
			-ERANGE);
	refs_dev_put(dev);
}

static void memdev_bad_arguments(struct kunit *test)
{
	struct refs_dev *dev = NULL;
	u8 buf[4];

	KUNIT_ASSERT_EQ(test, refs_memdev_create(sample, sizeof(sample), &dev), 0);
	KUNIT_EXPECT_EQ(test, refs_dev_read(dev, 0, buf, 0), -EINVAL);
	KUNIT_EXPECT_EQ(test, refs_dev_read(dev, 0, NULL, 1), -EINVAL);
	KUNIT_EXPECT_EQ(test, refs_dev_read(NULL, 0, buf, 1), -EINVAL);
	refs_dev_put(dev);
	refs_dev_put(NULL);
	KUNIT_EXPECT_EQ(test, refs_memdev_create(sample, 0, &dev), -EINVAL);
	KUNIT_EXPECT_EQ(test, refs_memdev_create(NULL, 4, &dev), -EINVAL);
}

static int failing_read(struct refs_dev *dev, u64 off, void *buf, size_t len)
{
	return -EIO;
}

static const struct refs_dev_ops failing_ops = {
	.read = failing_read,
};

static void backend_error_propagates(struct kunit *test)
{
	struct refs_dev dev = { .ops = &failing_ops, .size = 64 };
	u8 buf[8];

	KUNIT_EXPECT_EQ(test, refs_dev_read(&dev, 0, buf, sizeof(buf)), -EIO);
	/* the range check runs before the back end */
	KUNIT_EXPECT_EQ(test, refs_dev_read(&dev, 60, buf, sizeof(buf)), -ERANGE);
}

static struct kunit_case refs_dev_test_cases[] = {
	KUNIT_CASE(refs_le_loads),
	KUNIT_CASE(memdev_read_in_range),
	KUNIT_CASE(memdev_read_at_end),
	KUNIT_CASE(memdev_read_past_end),
	KUNIT_CASE(memdev_read_overflow),
	KUNIT_CASE(memdev_bad_arguments),
	KUNIT_CASE(backend_error_propagates),
	{}
};

static struct kunit_suite refs_dev_test_suite = {
	.name = "refs_dev",
	.test_cases = refs_dev_test_cases,
};

kunit_test_suite(refs_dev_test_suite);
