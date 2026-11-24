// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_kpcache_test.c - KUnit tests of the kernel's verified-page cache
 * (spec 012 T007, T008): matching on the whole key, the LRU bound, a
 * second page of one key not taken, a page larger than the cache not
 * taken, a held page valid after it left the cache. Kernel only (the
 * userspace cache has its own test, pcache_lru). Test data is invented.
 */
#include <kunit/test.h>
#include <linux/mm.h>
#include <linux/slab.h>

#include "../refs_kernel.h"
#include "../refs_pcache.h"

#define PSZ	16384

/* A page of @fill for put(): the cache takes it over */
static void *kp_page(u8 fill)
{
	u8 *p = kvmalloc(PSZ, GFP_KERNEL);

	if (p)
		memset(p, fill, PSZ);
	return p;
}

static void kpcache_lru(struct kunit *test)
{
	const struct refs_pcache_ops *ops = &refs_kpcache_ops;
	struct refs_pcache_key k[4];
	void *c = ops->create(3 * PSZ), *ref, *ref0, *buf;
	const u8 *p, *held;
	unsigned int i;

	KUNIT_ASSERT_NOT_NULL(test, c);
	memset(k, 0, sizeof(k));
	for (i = 0; i < 4; i++) {
		k[i].lcn[0] = 200 + i;
		k[i].digest = 0x5A00 + i;
		k[i].table_id = 0x701;
		k[i].size = PSZ;
		k[i].csum_type = 2;
	}
	for (i = 0; i < 3; i++) {
		buf = kp_page(i + 1);
		KUNIT_ASSERT_NOT_NULL(test, buf);
		KUNIT_ASSERT_EQ(test, ops->put(c, &k[i], buf, &ref), 0);
		ops->release(c, ref);
	}
	/* a second page under the same key is not taken: the caller's */
	buf = kp_page(9);
	KUNIT_ASSERT_NOT_NULL(test, buf);
	KUNIT_EXPECT_NE(test, ops->put(c, &k[0], buf, &ref), 0);
	kvfree(buf);
	p = ops->get(c, &k[0], &ref);
	KUNIT_ASSERT_NOT_NULL(test, p);
	KUNIT_EXPECT_EQ(test, p[PSZ - 1], 1);
	ops->release(c, ref);
	/* any field differing is a miss */
	k[1].digest ^= 1;
	KUNIT_EXPECT_NULL(test, ops->get(c, &k[1], &ref));
	k[1].digest ^= 1;
	k[1].lcn[3] = 9;
	KUNIT_EXPECT_NULL(test, ops->get(c, &k[1], &ref));
	k[1].lcn[3] = 0;
	k[1].table_id++;
	KUNIT_EXPECT_NULL(test, ops->get(c, &k[1], &ref));
	k[1].table_id--;
	/*
	 * hold k[0], then a fourth page evicts the least recently used one
	 * (k[1]); k[0], still held, stays readable even once it leaves
	 */
	held = ops->get(c, &k[0], &ref0);
	KUNIT_ASSERT_NOT_NULL(test, held);
	buf = kp_page(4);
	KUNIT_ASSERT_NOT_NULL(test, buf);
	KUNIT_ASSERT_EQ(test, ops->put(c, &k[3], buf, &ref), 0);
	ops->release(c, ref);
	KUNIT_EXPECT_NULL(test, ops->get(c, &k[1], &ref));
	p = ops->get(c, &k[2], &ref);
	KUNIT_ASSERT_NOT_NULL(test, p);
	KUNIT_EXPECT_EQ(test, p[0], 3);
	ops->release(c, ref);
	/* two more pages push k[0] out while it is held */
	for (i = 1; i < 3; i++) {
		k[i].digest += 0x100;
		buf = kp_page(5);
		KUNIT_ASSERT_NOT_NULL(test, buf);
		KUNIT_ASSERT_EQ(test, ops->put(c, &k[i], buf, &ref), 0);
		ops->release(c, ref);
	}
	KUNIT_EXPECT_NULL(test, ops->get(c, &k[0], &ref));
	KUNIT_EXPECT_EQ(test, held[0], 1);	/* still valid: KASAN checks */
	ops->release(c, ref0);			/* frees it */
	ops->destroy(c);

	/* a page larger than the cache is not taken */
	c = ops->create(PSZ - 1);
	KUNIT_ASSERT_NOT_NULL(test, c);
	buf = kp_page(1);
	KUNIT_ASSERT_NOT_NULL(test, buf);
	KUNIT_EXPECT_NE(test, ops->put(c, &k[0], buf, &ref), 0);
	kvfree(buf);
	ops->destroy(c);
}

static struct kunit_case refs_kpcache_test_cases[] = {
	KUNIT_CASE(kpcache_lru),
	{}
};

static struct kunit_suite refs_kpcache_test_suite = {
	.name = "refs_kpcache",
	.test_cases = refs_kpcache_test_cases,
};

kunit_test_suite(refs_kpcache_test_suite);
