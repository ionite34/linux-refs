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
	/* selector bit 0x20: the 1.x superblock, a 16 KiB block (spec 016) */
	if (data[0] & 0x20) {
		fuzz_v1x(&v, 2);
		memset(buf, 0, v.page_size);
		memcpy(buf, data + 1, size - 1 < v.page_size ? size - 1 :
		       v.page_size);
		if (refs_supb_parse(buf, &v, REFS_V1X_SUPB_BLOCK, &sb))
			return 0;
		FUZZ_ASSERT(sb.ckpt_lcn[0] > REFS_V1X_SUPB_BLOCK &&
			    sb.ckpt_lcn[0] <= v.v1x_blocks - 3);
		FUZZ_ASSERT(sb.ckpt_lcn[1] > REFS_V1X_SUPB_BLOCK &&
			    sb.ckpt_lcn[1] <= v.v1x_blocks - 3);
		return 0;
	}
	fuzz_layout(data[0], &v);
	memset(buf, 0, v.cluster_size);
	memcpy(buf, data + 1, size - 1 < v.cluster_size ? size - 1 : v.cluster_size);
	if (refs_supb_parse(buf, &v, REFS_SUPB_LCN, &sb))
		return 0;
	FUZZ_ASSERT(sb.ckpt_lcn[0] && sb.ckpt_lcn[0] < v.clusters);
	FUZZ_ASSERT(sb.ckpt_lcn[1] && sb.ckpt_lcn[1] < v.clusters);
	return 0;
}
