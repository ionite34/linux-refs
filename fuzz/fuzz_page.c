// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_page.c - libFuzzer harness for B+ tree page checks (spec 003 T021).
 * Input: one byte (layout, bit 7: root page expected), then the page. The
 * self LCNs, volume signature and table ID are taken from the page itself,
 * so the fuzzer reaches the index structures.
 */
#include "fuzz_common.h"

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	static u8 buf[65536];
	struct refs_page pg = {};
	u64 lcns[REFS_REF_LCNS];
	struct refs_vbr v;
	struct refs_row row;
	u32 i;

	if (size < 2)
		return 0;
	refs_user_set_log_quiet(true);
	/* selector bit 0x20: a 1.x page of 16 KiB (spec 016) */
	if (data[0] & 0x20)
		fuzz_v1x(&v, 2);
	else
		fuzz_layout(data[0], &v);
	memset(buf, 0, v.page_size);
	memcpy(buf, data + 1, size - 1 < v.page_size ? size - 1 : v.page_size);
	for (i = 0; i < REFS_REF_LCNS; i++)
		lcns[i] = refs_le64(buf + REFS_HDR_SELF_LCN_OFF + 8 * i);
	if (v.v1x)
		lcns[0] = refs_le64(buf + REFS_V1X_HDR_BLOCK_OFF);
	pg.data = buf;
	pg.size = v.page_size;
	if (refs_page_parse(&pg, lcns, refs_le32(buf + REFS_HDR_VOLSIG_OFF),
			    refs_le64(buf + (v.v1x ? REFS_V1X_HDR_TABLE_OFF :
					     REFS_HDR_TABLE_LO_OFF)),
			    (data[0] & 0x80 ? REFS_PAGE_ROOT : 0) |
			    (data[0] & 0x40 ? REFS_PAGE_COMPACT : 0) |
			    (v.v1x ? REFS_PAGE_V1X : 0)))
		return 0;
	FUZZ_ASSERT(pg.kidx + 4ULL * pg.nrows <= pg.size);
	for (i = 0; i < pg.nrows; i++) {
		refs_page_row(&pg, i, &row);
		FUZZ_ASSERT(row.key >= buf && row.key + row.key_len <= buf + pg.size);
		FUZZ_ASSERT(row.val >= buf && row.val + row.val_len <= buf + pg.size);
		fuzz_touch_row(NULL, &row);
	}
	return 0;
}
