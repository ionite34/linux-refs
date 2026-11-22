/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_cont.h - the container table and virtual-to-real LCN translation
 * (docs/format/containers.md, spec 003 FR-060, FR-061).
 */
#ifndef REFS_CONT_H
#define REFS_CONT_H

#include "refs_ckpt.h"
#include "refs_page.h"

/**
 * struct refs_cont - one container (F-CONT-002 to F-CONT-009)
 * @id: container ID
 * @start: real start LCN of its single range
 * @len: length of the range in clusters
 * @flags: the u32 at value +0x14 (F-FEAT-027): bit 0x2 compressed, 0x8
 *	compacted; translation refuses both
 */
struct refs_cont {
	u64 id;
	u64 start;
	u64 len;
	u32 flags;
};

/**
 * struct refs_cmap - the container table, sorted by ID
 * @n: clusters per container (F-CONT-011)
 * @vol_clusters: volume length in clusters
 * @max: room in @e
 * @count: containers in @e
 * @e: the containers
 */
struct refs_cmap {
	u64 n;
	u64 vol_clusters;
	u32 max;
	u32 count;
	struct refs_cont *e;
};

int refs_cmap_init(struct refs_cmap *m, const struct refs_vbr *v);
void refs_cmap_free(struct refs_cmap *m);
int refs_cmap_add_row(struct refs_cmap *m, const struct refs_row *row);
int refs_cmap_load(struct refs_cmap *m, const struct refs_pctx *pc,
		   const struct refs_pageref *root, u64 table_id);
int refs_cmap_load_pair(struct refs_cmap *m, const struct refs_pctx *pc,
			const struct refs_ckpt *ck, int *copy);
int refs_vlcn_to_lcn(const struct refs_cmap *m, u64 vlcn, u64 *lcn);

#endif /* REFS_CONT_H */
