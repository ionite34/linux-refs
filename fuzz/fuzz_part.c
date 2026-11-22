// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_part.c - libFuzzer harness for the partition table scanner (spec
 * 006 T013, FR-092): the input is a whole disk image (a memory device);
 * refs_part_scan() reads the fixed VHD footer, a GPT with 512- or
 * 4096-byte sectors (and its backup), an MBR, or ReFS at offset 0. Every
 * accepted result is checked against the disk, then printed as the tools
 * print it (GPT names through the UTF-16 display conversion).
 */
#include <stdio.h>

#include "fuzz_common.h"
#include "refs_part.h"
#include "refs_tool.h"

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	static struct refs_disk d;
	struct refs_dev *dev = NULL;
	static FILE *null;
	u32 i;
	int ret;

	if (!size)
		return 0;
	refs_user_set_log_quiet(true);
	if (!null)
		null = fopen("/dev/null", "w");
	if (refs_memdev_create(data, size, &dev))
		return 0;
	ret = refs_part_scan(dev, &d);
	if (!ret) {
		/* what an accepted table guarantees */
		FUZZ_ASSERT(d.size <= size);
		FUZZ_ASSERT(d.count <= REFS_PART_MAX);
		FUZZ_ASSERT(d.sector == 512 || d.sector == 4096);
		FUZZ_ASSERT(!d.vhd || d.size == size - 512);
		for (i = 0; i < d.count; i++) {
			const struct refs_part *p = &d.part[i];

			FUZZ_ASSERT(p->num >= 1 && p->num <= REFS_PART_MAX);
			FUZZ_ASSERT(p->size && p->start <= d.size &&
				    p->size <= d.size - p->start);
			FUZZ_ASSERT(p->name_len <= REFS_PART_NAME_UNITS);
			FUZZ_ASSERT(!p->refs || !p->extended);
		}
		if (null)
			refs_part_print(null, "fuzz", &d);
	} else {
		FUZZ_ASSERT(ret == -EUCLEAN || ret == -EOPNOTSUPP ||
			    ret == -ENOMEM);
	}
	refs_dev_put(dev);
	return 0;
}
