// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_log.c - libFuzzer harness for the redo-log record parser (release
 * 1.5 F3, spec 026): the input is one log entry of up to 16 blocks of 4
 * KiB (its first byte gives the number of blocks); every record's path
 * elements and values are taken and touched.
 */
#include <stdlib.h>
#include <string.h>

#include "refs_log.h"
#include "refs_user.h"

#define BLOCK	4096
#define MAXBLK	16

static u8 sink;	/* the bytes are touched, so a bad bound shows */

static int each(void *ctx, const struct refs_log_rec *r)
{
	const u8 *k, *v;
	u32 holder, schema, klen, vlen, i;

	if (!r->len || r->len > MAXBLK * BLOCK)
		__builtin_trap();
	for (i = 0; i < r->npath && i < 64; i++)
		if (!refs_log_path(r, i, &holder, &schema, &k, &klen) && klen)
			sink ^= k[klen - 1];
	for (i = 0; i < r->nval && i < 64; i++)
		if (!refs_log_value(r, i, &v, &vlen) && vlen)
			sink ^= v[vlen - 1];
	(void)refs_log_op_name(r->op);
	return 0;
}

/* Entry point required by libFuzzer (name and signature are fixed). */
int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	u32 nblk;
	u8 *buf;

	if (size < 2)
		return 0;
	refs_user_set_log_quiet(true);
	nblk = data[0] % MAXBLK + 1;
	buf = calloc(nblk, BLOCK);
	if (!buf)
		return 0;
	memcpy(buf, data + 1, size - 1 < (size_t)nblk * BLOCK ?
	       size - 1 : (size_t)nblk * BLOCK);
	refs_log_entry_records(buf, nblk, 1, true, each, NULL);
	free(buf);
	return 0;
}
