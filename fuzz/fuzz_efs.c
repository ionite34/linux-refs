// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_efs.c - libFuzzer harness for the $EFS parser (spec 017 T002;
 * F-FEAT-042 to F-FEAT-047): a $EFS value checked and indexed by
 * refs_efs_parse(); every part it hands out must lie inside its own copy
 * of the body.
 *
 * The same input, cut to 48 and 64 bytes, is also checked as an unwrapped
 * file key block and a version 4 master key block.
 *
 * Input: the whole $EFS value (value header and body).
 */
#include "fuzz_common.h"
#include "refs_efs.h"

static bool inside(const struct refs_efs *efs, const u8 *p, u32 len)
{
	return p >= efs->body && len <= efs->len &&
	       (size_t)(p - efs->body) <= efs->len - len;
}

static void check_efs(const struct refs_efs *efs)
{
	u32 i;

	FUZZ_ASSERT(efs->body && efs->len);
	FUZZ_ASSERT(efs->version == 2 || efs->version == 4);
	FUZZ_ASSERT(efs->n && efs->n <= REFS_EFS_MAX_ENTRIES);
	if (efs->version == 4) {
		FUZZ_ASSERT(inside(efs, efs->wfek, REFS_EFS_V4_WFEK_LEN));
		FUZZ_ASSERT(inside(efs, efs->wiv, REFS_EFS_V4_WIV_LEN));
	}
	for (i = 0; i < efs->n; i++) {
		const struct refs_efs_entry *e = &efs->e[i];

		FUZZ_ASSERT(inside(efs, e->thumb, REFS_EFS_THUMB_LEN));
		if (e->prot == REFS_EFS_PROT_UNSUP) {
			FUZZ_ASSERT(efs->version == 4);
			continue;
		}
		FUZZ_ASSERT(e->wrapped_len && e->wrapped_len <= REFS_EFS_KEY_MAX);
		FUZZ_ASSERT(inside(efs, e->wrapped, e->wrapped_len));
		FUZZ_ASSERT((e->prot == REFS_EFS_PROT_FEK) ==
			    (efs->version == 2));
		fuzz_touch_row(NULL, &(struct refs_row){
			.key = e->thumb, .key_len = REFS_EFS_THUMB_LEN,
			.val = e->wrapped, .val_len = e->wrapped_len });
	}
}

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	struct refs_efs efs;
	const u8 *key;

	if (size > 65536)
		return 0;
	refs_user_set_log_quiet(true);
	if (!refs_efs_fek_parse(data, size < REFS_EFS_FEK_LEN ? size :
				REFS_EFS_FEK_LEN, &key))
		FUZZ_ASSERT(key == data + 16 && size >= REFS_EFS_FEK_LEN);
	if (!refs_efs_master_parse(data, size < REFS_EFS_V4_MASTER_LEN ? size :
				   REFS_EFS_V4_MASTER_LEN, &key))
		FUZZ_ASSERT(key == data + 0x1C && size >= REFS_EFS_V4_MASTER_LEN);
	if (!refs_efs_parse(data, size, &efs)) {
		check_efs(&efs);
		refs_efs_free(&efs);
	} else {
		FUZZ_ASSERT(!efs.body && !efs.n);
	}
	return 0;
}
