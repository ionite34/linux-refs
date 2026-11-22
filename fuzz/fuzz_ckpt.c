// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_ckpt.c - libFuzzer harness for the checkpoint parser (spec 003
 * T021). Input: one byte selecting the layout, then the cluster.
 */
#include "fuzz_common.h"
#include "refs_ckpt.h"

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	static u8 buf[65536];
	struct refs_ckpt ck;
	struct refs_vbr v;
	int i;

	if (size < 2)
		return 0;
	refs_user_set_log_quiet(true);
	fuzz_layout(data[0], &v);
	memset(buf, 0, v.cluster_size);
	memcpy(buf, data + 1, size - 1 < v.cluster_size ? size - 1 : v.cluster_size);
	if (refs_ckpt_parse(buf, &v, RB_CKPT_LCN0, &ck))
		return 0;
	FUZZ_ASSERT(ck.ref_size == 0x30 || ck.ref_size == 0x68);
	for (i = 0; i < REFS_CKPT_ROOT_COUNT; i++)
		FUZZ_ASSERT(ck.roots[i].digest_len == 4 ||
			    ck.roots[i].digest_len == 8);
	return 0;
}
