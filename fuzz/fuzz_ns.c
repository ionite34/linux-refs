// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_ns.c - libFuzzer harness for the namespace parsers (spec 004 T014):
 * records, name rows and references, name equality, and the UTF
 * conversions of the tools. Input: one selector byte, then the data.
 */
#include "fuzz_common.h"
#include "refs_ns.h"
#include "refs_upcase.h"
#include "refs_utf.h"

static u16 map[REFS_UPCASE_ENTRIES];

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	static bool init;
	struct refs_record r;
	struct refs_entry e;
	struct refs_row row;
	u8 out[2 * 512];
	char disp[3 * 512 + 8];
	size_t units, n;
	u16 klen;

	if (size < 2)
		return 0;
	refs_user_set_log_quiet(true);
	if (!init) {
		rb_upcase_map(map);
		init = true;
	}
	switch (data[0] % 4) {
	case 0:		/* a record value (F-REC-002 to F-REC-026) */
		if (!refs_record_parse(data + 1, size - 1, data[0] >> 4 & 3, &r))
			FUZZ_ASSERT(r.is_dir ? (r.attributes & 0x10) :
					       r.attributes != 0);
		break;
	case 1:		/* a directory row: u16 key length, key, value */
		if (size < 3)
			return 0;
		klen = refs_le16(data + 1);
		if (klen > size - 3)
			return 0;
		row.key = data + 3;
		row.key_len = klen;
		row.val = data + 3 + klen;
		row.val_len = size - 3 - klen;
		row.flags = 0;
		if (!refs_ns_row_entry(&row, 0x600, &e)) {
			FUZZ_ASSERT(e.name >= row.key &&
				    e.name + 2 * e.name_len <= row.key + klen);
			fuzz_touch_row(NULL, &row);
		}
		break;
	case 2:		/* two names: equal exactly implies equal ignoring case */
		n = (size - 1) / 4;
		if (refs_name_eq_exact(data + 1, n, data + 1 + 2 * n, n))
			FUZZ_ASSERT(refs_name_eq_nocase(map, data + 1, n,
							data + 1 + 2 * n, n));
		break;
	case 3:		/* UTF-8 -> UTF-16 -> display must give the input */
		if (!refs_utf8_to_utf16((const char *)data + 1, size - 1, out,
					sizeof(out) / 2, &units)) {
			n = refs_utf16_to_display(out, units, disp, sizeof(disp));
			if (n < sizeof(disp) && !memchr(data + 1, '\\', size - 1))
				FUZZ_ASSERT(n == size - 1 &&
					    !memcmp(disp, data + 1, n));
		}
		refs_utf16_to_display(data + 1, (size - 1) / 2, disp,
				      sizeof(disp));
		break;
	}
	return 0;
}
