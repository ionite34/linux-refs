/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_supb.h - superblock (docs/format/superblock.md).
 */
#ifndef REFS_SUPB_H
#define REFS_SUPB_H

#include "refs_format.h"
#include "refs_vbr.h"

/**
 * struct refs_supb - the chosen superblock copy
 * @copy: 0 primary, 1 and 2 the backups (F-SUPB-002 to F-SUPB-004)
 * @lcn: real LCN of that copy
 * @guid: volume GUID (F-SUPB-007)
 * @volsig: XOR of the four GUID words, found in every page header
 *	(F-SUPB-007, F-BTREE-004)
 * @ckpt_lcn: real LCNs of the two checkpoint copies (F-SUPB-014)
 * @key: 1.x: the copy selection key at +0x48 (F-V1X-031)
 *
 * On ReFS 1.x @lcn and @ckpt_lcn are 16 KiB block numbers and @volsig is
 * 0 (no page carries one, F-V1X-005).
 */
struct refs_supb {
	int copy;
	u64 lcn;
	u8 guid[16];
	u32 volsig;
	u64 ckpt_lcn[REFS_SUPB_CKPT_COUNT];
	u64 key;
};

int refs_supb_parse(const u8 *buf, const struct refs_vbr *v, u64 lcn,
		    struct refs_supb *sb);
int refs_supb_read(struct refs_dev *dev, const struct refs_vbr *v,
		   struct refs_supb *sb);

#endif /* REFS_SUPB_H */
