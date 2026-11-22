// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_dev.c - bounds-checked device reads and the memory-backed device.
 *
 * Shared core: compiled unchanged into the kernel module and the userspace
 * library. Uses only refs_env.h and refs_shim.h.
 */
#include "refs_shim.h"

/**
 * refs_dev_read() - read a byte range from a device
 * @dev: the device
 * @off: byte offset of the first byte
 * @buf: destination, at least @len bytes
 * @len: number of bytes, must be greater than zero
 *
 * The whole range must lie inside the device; a request that is partly
 * outside is refused rather than shortened, so a caller never gets fewer
 * bytes than it asked for.
 *
 * Return: 0 on success, -EINVAL for a missing device or buffer or a zero
 * length, -ERANGE for a range outside the device (including offset
 * overflow), or the error of the back end.
 */
int refs_dev_read(struct refs_dev *dev, u64 off, void *buf, size_t len)
{
	u64 end;

	if (unlikely(!dev || !dev->ops || !dev->ops->read || !buf || !len))
		return -EINVAL;
	if (unlikely(check_add_overflow(off, (u64)len, &end)))
		return -ERANGE;
	if (unlikely(end > dev->size))
		return -ERANGE;
	return dev->ops->read(dev, off, buf, len);
}

/**
 * refs_dev_put() - release a device
 * @dev: the device; NULL is allowed
 */
void refs_dev_put(struct refs_dev *dev)
{
	if (dev && dev->ops && dev->ops->release)
		dev->ops->release(dev);
}

static int refs_memdev_read(struct refs_dev *dev, u64 off, void *buf,
			    size_t len)
{
	memcpy(buf, (const u8 *)dev->priv + off, len);
	return 0;
}

static void refs_memdev_release(struct refs_dev *dev)
{
	refs_free(dev->priv);
	refs_free(dev);
}

static const struct refs_dev_ops refs_memdev_ops = {
	.read = refs_memdev_read,
	.release = refs_memdev_release,
};

/**
 * refs_memdev_create() - create a device backed by a copy of a buffer
 * @data: the bytes of the volume
 * @len: number of bytes, must be greater than zero
 * @out: receives the new device; release it with refs_dev_put()
 *
 * Used by unit tests and fuzz harnesses.
 *
 * Return: 0 on success, -EINVAL for missing arguments or a zero length,
 * -ENOMEM if memory is short.
 */
int refs_memdev_create(const void *data, size_t len, struct refs_dev **out)
{
	struct refs_dev *dev;
	void *copy;

	if (!data || !len || !out)
		return -EINVAL;
	dev = refs_zalloc(sizeof(*dev));
	if (!dev)
		return -ENOMEM;
	copy = refs_zalloc(len);
	if (!copy) {
		refs_free(dev);
		return -ENOMEM;
	}
	memcpy(copy, data, len);
	dev->ops = &refs_memdev_ops;
	dev->priv = copy;
	dev->size = len;
	*out = dev;
	return 0;
}
