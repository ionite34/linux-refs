// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_ea.c - libFuzzer harness for the extended attribute parser (spec
 * 015 T006; F-FEAT-054 to F-FEAT-058): an EA information and an EA list
 * checked and indexed by refs_ea_parse(), then looked up by name, read for
 * WSL's values and turned into xattr names.
 *
 * Input: one byte with the length of the EA information value, that value,
 * then the EA list value.
 */
#include "fuzz_common.h"
#include "refs_ea.h"

static void check_set(const struct refs_ea_set *s)
{
	char name[REFS_EA_XATTR_NAME_MAX + 1];
	struct refs_ea_wsl w;
	u32 i;
	int n;

	FUZZ_ASSERT(s->n && s->list && s->list_len);
	for (i = 0; i < s->n; i++) {
		const struct refs_ea *e = &s->e[i];
		const struct refs_ea *g;

		/* every entry lies inside the list copy */
		FUZZ_ASSERT(e->name_len && !(e->flags & ~REFS_EA_FLAG_NEED));
		FUZZ_ASSERT(e->name >= s->list && e->val > e->name &&
			    e->val + e->val_len <= s->list + s->list_len);
		fuzz_touch_row(NULL, &(struct refs_row){
			.key = e->name, .key_len = e->name_len,
			.val = e->val, .val_len = e->val_len });
		/* a lookup by its own name finds an entry of that name */
		g = refs_ea_get(s, e->name, e->name_len);
		FUZZ_ASSERT(g && g->name_len == e->name_len);
		n = refs_ea_xattr_name(e, REFS_EA_XATTR_SYSTEM, name,
				       sizeof(name));
		if (n >= 0)
			FUZZ_ASSERT((size_t)n == strlen(name) &&
				    n <= REFS_EA_XATTR_NAME_MAX);
		refs_ea_xattr_name(e, REFS_EA_XATTR_USER, name, sizeof(name));
	}
	refs_ea_wsl(s, &w);
	FUZZ_ASSERT(!(w.have & ~(REFS_WSL_UID | REFS_WSL_GID |
				 REFS_WSL_MODE | REFS_WSL_DEV)));
}

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	struct refs_ea_set s;
	u32 ilen;

	if (size < 1 || size > 2 * 65536)
		return 0;
	refs_user_set_log_quiet(true);
	ilen = data[0];
	if (ilen > size - 1)
		return 0;
	if (!refs_ea_parse(data + 1, ilen, data + 1 + ilen, size - 1 - ilen,
			   &s)) {
		check_set(&s);
		refs_ea_free(&s);
	} else {
		FUZZ_ASSERT(!s.n && !s.e && !s.list);
	}
	return 0;
}
