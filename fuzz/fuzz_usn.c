// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_usn.c - libFuzzer harness for the change journal records (release
 * 1.5 F4, spec 027): the first 40 bytes are a checkpoint payload (First
 * USN, Next USN, W, E) for the segments of F-USN-005, the next 8 the USN
 * of the stretch (also inside a page) and whether its end is known; the
 * rest is a stretch of the journal stream of up to 8 pages. Every
 * record's name is touched.
 */
#include <stdlib.h>
#include <string.h>

#include "refs_le.h"
#include "refs_usn.h"
#include "refs_user.h"

#define PAGE	4096
#define MAXPG	8

static u8 sink;	/* the bytes are touched, so a bad bound shows */

static int each(void *ctx, const struct refs_usn_rec *r)
{
	char reasons[64];

	if (!r->len || r->len % 8)
		__builtin_trap();
	if (r->name && r->name_units)
		sink ^= r->name[2 * r->name_units - 1];
	refs_usn_reasons(r->reason, reasons, sizeof(reasons));
	return 0;
}

/* Entry point required by libFuzzer (name and signature are fixed). */
int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	struct refs_usn_seg seg[2];
	u64 state[4], base, end, next;
	size_t len;
	u32 nseg, i;
	u8 *buf;

	if (size < 48)
		return 0;
	refs_user_set_log_quiet(true);
	for (i = 0; i < 4; i++)
		state[i] = refs_le64(data + 8 * i);
	if (!refs_usn_segments(state, refs_le64(data + 32), seg, &nseg)) {
		if (nseg > 2)
			__builtin_trap();
		for (i = 0; i < nseg; i++)
			if (seg[i].off > seg[i].stop ||
			    seg[i].stop > refs_le64(data + 32))
				__builtin_trap();
	}
	data += 40;
	size -= 40;
	base = (u64)(data[0] % 4) * PAGE + (u64)(data[0] / 4) * 8;
	end = data[1] & 1 ? U64_MAX : base + (refs_le32(data + 2) % (MAXPG * PAGE));
	len = size - 8 < MAXPG * PAGE ? size - 8 : MAXPG * PAGE;
	buf = malloc(len ? len : 1);	/* exact size: ASan sees a read past it */
	if (!buf)
		return 0;
	memcpy(buf, data + 8, len);
	refs_usn_iter(buf, len, base, end, each, NULL, &next);
	if (next < base || next > base + len)
		__builtin_trap();
	free(buf);
	return 0;
}
