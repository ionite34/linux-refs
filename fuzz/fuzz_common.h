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
 * The geometry of a ReFS 1.x volume of RB_V1X_BLOCKS blocks (spec 016
 * T009), as refs_vbr_parse() gives it for rb_v1x_volume()
 */
static inline void fuzz_v1x(struct refs_vbr *v, u8 minor)
{
	memset(v, 0, sizeof(*v));
	v->v1x = true;
	v->major = 1;
	v->minor = minor;
	v->sector_size = 512;
	v->cluster_size = 65536;
	v->sectors = (u64)RB_V1X_BLOCKS * REFS_V1X_BLOCK_SIZE / 512;
	v->clusters = (u64)RB_V1X_BLOCKS * REFS_V1X_BLOCK_SIZE / 65536;
	v->exact_clusters = true;
	v->page_size = REFS_V1X_BLOCK_SIZE;
	v->v1x_blocks = RB_V1X_BLOCKS;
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
