// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_vbr.c - libFuzzer harness for the VBR parser (spec 003 T021).
 * Input: 8 bytes device size, then the first sector; one more byte
 * selects force_version.
 */
#include "fuzz_common.h"

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	u8 sec[REFS_VBR_SECTOR_SIZE] = {};
	struct refs_vbr v;
	u64 dev;

	if (size < 9)
		return 0;
	refs_user_set_log_quiet(true);
	dev = refs_le64(data);
	data += 8;
	size -= 8;
	memcpy(sec, data, size < sizeof(sec) ? size : sizeof(sec));
	if (refs_vbr_parse(sec, sizeof(sec), dev,
			   size > sizeof(sec) && (data[sizeof(sec)] & 1), &v))
		return 0;
	/*
	 * what an accepted VBR guarantees: 512-byte sectors, or 4096-byte
	 * sectors with one sector per cluster from 3.14 on (EXP-022; also an
	 * unknown later minor accepted with force_version), or with 1 or 16
	 * on 3.1 (EXP-089, EXP-090)
	 */
	FUZZ_ASSERT(v.sector_size == 512 ||
		    (v.sector_size == 4096 && v.cluster_size == 4096 &&
		     v.major == REFS_MAJOR && v.minor >= REFS_MINOR_4KN) ||
		    (v.sector_size == 4096 && v.major == REFS_MAJOR &&
		     v.minor == REFS_MINOR_31));
	FUZZ_ASSERT(v.cluster_size == 4096 || v.cluster_size == 65536);
	FUZZ_ASSERT(v.clusters && v.clusters * v.cluster_size <= dev);
	FUZZ_ASSERT(v.page_size == v.clusters_per_page * v.cluster_size);
	FUZZ_ASSERT(v.clusters_per_container &&
		    v.container_size % v.cluster_size == 0);
	return 0;
}
