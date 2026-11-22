// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_kshim.c - kernel back end of the shim: memory, logging and the
 * block-device reader (spec 008 T002).
 */
#include <linux/blkdev.h>
#include <linux/highmem.h>
#include <linux/mm.h>
#include <linux/pagemap.h>
#include <linux/printk.h>
#include <linux/ratelimit.h>
#include <linux/slab.h>

#include <linux/crc32.h>
#if IS_ENABLED(CONFIG_CRC64)
#include <linux/crc64.h>
#endif

#include "refs_kernel.h"
#include "refs_crc.h"

/**
 * refs_zalloc() - allocate zeroed memory
 * @size: number of bytes
 *
 * Context: may sleep.
 * Return: the memory, or NULL if it cannot be allocated.
 */
void *refs_zalloc(size_t size)
{
	return kvzalloc(size, GFP_KERNEL);
}

/**
 * refs_free() - free memory from refs_zalloc()
 * @ptr: the memory; NULL is allowed
 */
void refs_free(void *ptr)
{
	kvfree(ptr);
}

/**
 * refs_crc32c_update() - CRC-32C register update from the kernel library
 * @crc: register value
 * @p: data
 * @len: length in bytes
 *
 * Return: the new register value (no inversion, like crc32c()).
 */
u32 refs_crc32c_update(u32 crc, const void *p, size_t len)
{
	return crc32c(crc, p, len);
}

/**
 * refs_crc64_update() - CRC-64/NVME register update
 * @crc: register value
 * @p: data
 * @len: length in bytes
 *
 * Uses crc64_nvme() when the kernel has CONFIG_CRC64 (it inverts on entry
 * and exit, so the register is inverted around the call), else the table
 * code of refs_crc.c.
 *
 * Return: the new register value.
 */
u64 refs_crc64_update(u64 crc, const void *p, size_t len)
{
#if IS_ENABLED(CONFIG_CRC64)
	return ~crc64_nvme(~crc, p, len);
#else
	return refs_crc64_generic(crc, p, len);
#endif
}

static void refs_vlog(enum refs_log_level level, const char *fmt,
		      va_list args)
{
	struct va_format vaf;
	va_list copy;

	/* a va_list parameter decays to a pointer; %pV needs a real va_list */
	va_copy(copy, args);
	vaf.fmt = fmt;
	vaf.va = &copy;
	switch (level) {
	case REFS_LOG_ERR:
		pr_err("refs: %pV\n", &vaf);
		break;
	case REFS_LOG_WARN:
		pr_warn("refs: %pV\n", &vaf);
		break;
	case REFS_LOG_INFO:
		pr_info("refs: %pV\n", &vaf);
		break;
	default:
		pr_debug("refs: %pV\n", &vaf);
		break;
	}
	va_end(copy);
}

/**
 * refs_log() - log a message to the kernel log
 * @level: severity
 * @fmt: printf-style format
 */
void refs_log(enum refs_log_level level, const char *fmt, ...)
{
	va_list args;

	va_start(args, fmt);
	refs_vlog(level, fmt, args);
	va_end(args);
}

static DEFINE_RATELIMIT_STATE(refs_log_rs, DEFAULT_RATELIMIT_INTERVAL,
			      DEFAULT_RATELIMIT_BURST);

/**
 * refs_log_ratelimited() - log with the kernel's default rate limit
 * @level: severity
 * @fmt: printf-style format
 */
void refs_log_ratelimited(enum refs_log_level level, const char *fmt, ...)
{
	va_list args;

	if (!__ratelimit(&refs_log_rs))
		return;
	va_start(args, fmt);
	refs_vlog(level, fmt, args);
	va_end(args);
}

/*
 * Reads through the block device's page cache, folio by folio, so that
 * 512- and 4096-byte logical sectors behave alike and repeated reads of
 * the same metadata come from memory. The range was checked against the
 * device size by refs_dev_read().
 */
static int refs_bdev_read(struct refs_dev *dev, u64 off, void *buf,
			  size_t len)
{
	struct block_device *bdev = dev->priv;
	struct address_space *mapping = bdev->bd_mapping;
	char *to = buf;

	while (len) {
		struct folio *folio;
		size_t in, n;

		folio = read_mapping_folio(mapping, off >> PAGE_SHIFT, NULL);
		if (IS_ERR(folio))
			return -EIO;
		in = offset_in_folio(folio, off);
		n = min_t(size_t, len, folio_size(folio) - in);
		memcpy_from_folio(to, folio, in, n);
		folio_put(folio);
		to += n;
		off += n;
		len -= n;
	}
	return 0;
}

static void refs_bdev_release(struct refs_dev *dev)
{
	kfree(dev);		/* the block device belongs to the superblock */
}

static const struct refs_dev_ops refs_bdev_ops = {
	.read = refs_bdev_read,
	.release = refs_bdev_release,
};

/**
 * refs_bdev_create() - create a device that reads from a block device
 * @bdev: the block device (not owned; it must outlive the device)
 * @out: receives the device; release it with refs_dev_put()
 *
 * Context: may sleep.
 * Return: 0, or -ENOMEM.
 */
int refs_bdev_create(struct block_device *bdev, struct refs_dev **out)
{
	struct refs_dev *dev = kzalloc(sizeof(*dev), GFP_KERNEL);

	if (!dev)
		return -ENOMEM;
	dev->ops = &refs_bdev_ops;
	dev->priv = bdev;
	dev->size = bdev_nr_bytes(bdev);
	*out = dev;
	return 0;
}
