/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * fuzz_common.h - shared helpers of the libFuzzer harnesses (spec 003
 * T021, T022). Fuzz builds define REFS_FUZZING: checksums never reject
 * (refs_util.h), so mutated inputs reach the parsers behind them.
 */
#ifndef REFS_FUZZ_COMMON_H
#define REFS_FUZZ_COMMON_H

#include <stdlib.h>
#include <string.h>

#include "refs_btree.h"
#include "refs_le.h"
#include "refs_user.h"
#include "tests/refs_build.h"

/* Abort the run: libFuzzer reports it as a crash with the input */
#define FUZZ_ASSERT(c) do { if (!(c)) __builtin_trap(); } while (0)

/* Checked geometry of builder layout @sel % 6 */
static inline const struct refs_bparams *fuzz_layout(u8 sel,
						     struct refs_vbr *v)
{
	const struct refs_bparams *bp = &rb_layouts[sel % RB_NLAYOUTS];
	u8 sec[REFS_VBR_SECTOR_SIZE];

	rb_vbr(sec, bp);
	FUZZ_ASSERT(!refs_vbr_parse(sec, sizeof(sec), rb_bytes(bp), false, v));
	return bp;
}

/*
 * Reads every byte of a row (through the instrumented CRC code, which the
 * compiler cannot drop), so ASan sees any out-of-bounds pointer.
 */
static inline int fuzz_touch_row(void *ctx, const struct refs_row *row)
{
	refs_crc32c_update(0, row->key, row->key_len);
	refs_crc32c_update(0, row->val, row->val_len);
	if (ctx)
		(*(u64 *)ctx)++;
	return 0;
}

#endif /* REFS_FUZZ_COMMON_H */
