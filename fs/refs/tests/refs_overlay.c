// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_overlay.c - test-only overlay device and damage helpers. Reads go
 * to the base device, then every patch that overlaps the range is copied
 * over the result in the order the patches were added (later ones win).
 * The overlay owns the base device and releases it with itself.
 */
#include "../refs_util.h"
#include "refs_build.h"
#include "refs_overlay.h"

struct ov_patch {
	struct ov_patch *next;
	u64 off;
	size_t len;
	u8 data[];
};

struct ov_priv {
	struct refs_dev *base;
	struct ov_patch *head;
	struct ov_patch *tail;
};

static int ov_read(struct refs_dev *dev, u64 off, void *buf, size_t len)
{
	struct ov_priv *ov = dev->priv;
	struct ov_patch *p;
	u64 end = off + len;	/* checked by refs_dev_read() */
	int ret;

	ret = refs_dev_read(ov->base, off, buf, len);
	if (ret)
		return ret;
	for (p = ov->head; p; p = p->next) {
		u64 from = p->off > off ? p->off : off;
		u64 to = p->off + p->len < end ? p->off + p->len : end;

		if (from < to)
			memcpy((u8 *)buf + (from - off), p->data + (from - p->off),
			       to - from);
	}
	return 0;
}

static void ov_release(struct refs_dev *dev)
{
	struct ov_priv *ov = dev->priv;
	struct ov_patch *p, *next;

	for (p = ov->head; p; p = next) {
		next = p->next;
		refs_free(p);
	}
	refs_dev_put(ov->base);
	refs_free(ov);
	refs_free(dev);
}

static const struct refs_dev_ops ov_ops = {
	.read = ov_read,
	.release = ov_release,
};

/**
 * refs_overlay_create() - wrap a device in an overlay
 * @base: the device to read from; owned by the overlay from now on, also
 *	when this function fails
 * @out: the overlay device
 *
 * Return: 0, -EINVAL or -ENOMEM.
 */
int refs_overlay_create(struct refs_dev *base, struct refs_dev **out)
{
	struct refs_dev *dev;
	struct ov_priv *ov;

	if (!base || !out)
		return -EINVAL;
	dev = refs_zalloc(sizeof(*dev));
	ov = refs_zalloc(sizeof(*ov));
	if (!dev || !ov) {
		refs_free(dev);
		refs_free(ov);
		refs_dev_put(base);
		return -ENOMEM;
	}
	ov->base = base;
	dev->ops = &ov_ops;
	dev->priv = ov;
	dev->size = base->size;
	*out = dev;
	return 0;
}

/**
 * refs_overlay_patch() - add a patch to an overlay
 * @ov: an overlay from refs_overlay_create()
 * @off: byte offset on the device
 * @data: the bytes reads will see
 * @len: number of bytes
 *
 * Return: 0, -EINVAL, -ERANGE (outside the device) or -ENOMEM.
 */
int refs_overlay_patch(struct refs_dev *ov, u64 off, const void *data,
		       size_t len)
{
	struct ov_priv *priv;
	struct ov_patch *p;

	if (!ov || ov->ops != &ov_ops || !data || !len)
		return -EINVAL;
	if (!refs_in_bounds(ov->size, off, len))
		return -ERANGE;
	p = refs_zalloc(sizeof(*p) + len);
	if (!p)
		return -ENOMEM;
	p->off = off;
	p->len = len;
	memcpy(p->data, data, len);
	priv = ov->priv;
	if (priv->tail)
		priv->tail->next = p;
	else
		priv->head = p;
	priv->tail = p;
	return 0;
}

/**
 * rb_overlay_flip() - flip bits of one byte as seen through an overlay
 * @ov: the overlay
 * @off: byte offset
 * @mask: bits to flip
 *
 * Return: 0 or an error from reading or patching.
 */
int rb_overlay_flip(struct refs_dev *ov, u64 off, u8 mask)
{
	u8 b;
	int ret = refs_dev_read(ov, off, &b, 1);

	if (ret)
		return ret;
	b ^= mask;
	return refs_overlay_patch(ov, off, &b, 1);
}

/**
 * rb_overlay_edit() - change a block as seen through an overlay
 * @ov: the overlay
 * @off: byte offset of the block
 * @len: block length (a sector for the VBR, a cluster otherwise)
 * @edit: changes the block in a buffer
 * @ctx: passed to @edit
 * @fix: checksum to recompute after the edit
 *
 * Return: 0 or an error.
 */
int rb_overlay_edit(struct refs_dev *ov, u64 off, size_t len,
		    void (*edit)(u8 *buf, void *ctx), void *ctx,
		    enum rb_fix fix)
{
	u8 *buf = refs_zalloc(len);
	int ret;

	if (!buf)
		return -ENOMEM;
	ret = refs_dev_read(ov, off, buf, len);
	if (!ret) {
		edit(buf, ctx);
		if (fix == RB_FIX_VBR)
			rb_vbr_fix_csum(buf);
		else if (fix == RB_FIX_SUPB)
			rb_supb_fix_csum(buf, len);
		else if (fix == RB_FIX_CKPT)
			rb_ckpt_fix_csum(buf, len);
		ret = refs_overlay_patch(ov, off, buf, len);
	}
	refs_free(buf);
	return ret;
}
