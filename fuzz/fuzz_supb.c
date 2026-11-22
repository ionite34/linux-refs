// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_supb.c - libFuzzer harness for the superblock parser (spec 003
 * T021). Input: one byte selecting the layout, then the cluster.
 */
#include "fuzz_common.h"
#include "refs_supb.h"

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	static u8 buf[65536];
	struct refs_supb sb;
	struct refs_vbr v;

	if (size < 2)
		return 0;
	refs_user_set_log_quiet(true);
	fuzz_layout(data[0], &v);
	memset(buf, 0, v.cluster_size);
	memcpy(buf, data + 1, size - 1 < v.cluster_size ? size - 1 : v.cluster_size);
	if (refs_supb_parse(buf, &v, REFS_SUPB_LCN, &sb))
		return 0;
	FUZZ_ASSERT(sb.ckpt_lcn[0] && sb.ckpt_lcn[0] < v.clusters);
	FUZZ_ASSERT(sb.ckpt_lcn[1] && sb.ckpt_lcn[1] < v.clusters);
	return 0;
}
