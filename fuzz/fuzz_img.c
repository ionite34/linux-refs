// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_img.c - libFuzzer harness for the image layer (spec 021 T007):
 * VHDX, VHD and qcow2 opened from untrusted bytes, then read.
 *
 * Input layout (sparse, so that a VHDX of a few MiB stays a small input):
 * 4 bytes file size (little-endian, taken modulo 16 MiB), then chunks of
 * 4 bytes offset, 2 bytes length and that many bytes, laid over a zeroed
 * file. The image is opened without a path (parents are refused), then
 * read in bounded pieces at offsets that depend on the virtual size: the
 * start, the end and a few in between. A crash, a sanitizer report, a
 * read that returns more or other than asked, or a hang is a finding.
 */
#include <stdlib.h>
#include <string.h>

#include "refs_img.h"
#include "refs_le.h"
#include "refs_user.h"

#define MAX_FILE	(16U << 20)
#define READ_LEN	(64U << 10)
#define READS		8

/* The file without a copy (refs_memdev_create() copies 16 MiB) */
static int buf_read(struct refs_dev *dev, u64 off, void *buf, size_t len)
{
	memcpy(buf, (const u8 *)dev->priv + off, len);
	return 0;
}

static void buf_release(struct refs_dev *dev)
{
	free(dev);
}

static const struct refs_dev_ops buf_ops = {
	.read = buf_read,
	.release = buf_release,
};

/* Entry point required by libFuzzer (name and signature are fixed). */
int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	struct refs_img_opts opts = { .cache_bytes = 1 << 20 };
	struct refs_img_info info;
	struct refs_dev *file, *dev;
	u32 fsize, i;
	size_t pos = 4;
	u8 *img, *buf;

	if (size < 4)
		return 0;
	refs_user_set_log_quiet(true);
	fsize = refs_le32(data) % MAX_FILE;
	if (fsize < 512)
		fsize = 512;
	img = calloc(1, fsize);
	buf = malloc(READ_LEN);
	if (!img || !buf)
		goto out;
	while (pos + 6 <= size) {
		u32 off = refs_le32(data + pos) % fsize;
		u32 len = refs_le16(data + pos + 4);

		pos += 6;
		if (len > size - pos)
			len = (u32)(size - pos);
		if (len > fsize - off)
			len = fsize - off;
		memcpy(img + off, data + pos, len);
		pos += len;
	}
	file = calloc(1, sizeof(*file));
	if (!file)
		goto out;
	file->ops = &buf_ops;
	file->priv = img;
	file->size = fsize;
	if (refs_img_open_dev(file, NULL, &opts, &dev, &info))
		goto out;
	for (i = 0; i < READS && dev->size; i++) {
		u64 len = dev->size < READ_LEN ? dev->size : READ_LEN;
		u64 off = (dev->size - len) / (READS - 1) * i;

		/* odd lengths and offsets cross block and cluster ends */
		if (i & 1 && len > 513)
			len -= 513;
		refs_dev_read(dev, off, buf, (size_t)len);
	}
	refs_dev_put(dev);
out:
	free(img);
	free(buf);
	return 0;
}
