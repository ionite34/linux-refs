// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_dev.c - libFuzzer harness for the device layer (spec 002, T011).
 *
 * Input layout: 8 bytes offset, 8 bytes length (both little-endian), then
 * the volume bytes. The harness reads that range through refs_dev_read() and
 * traps when the result disagrees with an independent range check or when
 * the bytes differ. Later specs add harnesses for the format parsers.
 */
#include <stdlib.h>
#include <string.h>

#include "refs_le.h"
#include "refs_user.h"

#define MAX_LEN 65536

/* Entry point required by libFuzzer (name and signature are fixed). */
int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	struct refs_dev *dev;
	size_t vol, len;
	bool inside;
	u64 off;
	u8 *buf;
	int ret;

	if (size <= 16)
		return 0;
	refs_user_set_log_quiet(true);
	off = refs_le64(data);
	len = (size_t)(refs_le64(data + 8) % (MAX_LEN + 1));
	vol = size - 16;
	if (refs_memdev_create(data + 16, vol, &dev))
		return 0;
	buf = malloc(len ? len : 1);
	if (!buf) {
		refs_dev_put(dev);
		return 0;
	}

	inside = len && off <= vol && len <= vol - off;
	ret = refs_dev_read(dev, off, buf, len);
	if (inside == !!ret)
		__builtin_trap();
	if (ret == 0 && memcmp(buf, data + 16 + off, len))
		__builtin_trap();

	free(buf);
	refs_dev_put(dev);
	return 0;
}
