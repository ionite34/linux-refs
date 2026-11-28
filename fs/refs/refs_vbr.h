/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_vbr.h - the volume boot record and the geometry derived from it
 * (docs/format/vbr.md).
 */
#ifndef REFS_VBR_H
#define REFS_VBR_H

#include "refs_shim.h"

/**
 * struct refs_vbr - values of a checked VBR and derived geometry
 * @sectors: volume length in sectors (F-VBR-007)
 * @sector_size: bytes per sector (F-VBR-008)
 * @cluster_size: bytes per cluster (F-VBR-008, F-VBR-009)
 * @major: major version (F-VBR-010)
 * @minor: minor version (F-VBR-011)
 * @csum_type: data (stream) checksum type: the u16 at +0x2A when flag
 *	0x40 is set, else 2 (F-VBR-012, F-FEAT-031)
 * @flags: VBR flags (F-VBR-013)
 * @serial: volume serial number (F-VBR-015)
 * @container_size: container size in bytes (F-VBR-016); 64 MiB for a 0
 *	field on 3.1 (F-V31-004)
 * @cont_size_default: @container_size is the 3.1 default, not the field
 * @vbr_len: VBR length (F-VBR-005)
 * @clusters: volume length in whole clusters (F-SUPB-005)
 * @exact_clusters: the volume length is a whole number of clusters
 * @page_size: B+ tree page size (F-BTREE-010, F-BTREE-011)
 * @clusters_per_page: clusters per B+ tree page
 * @clusters_per_container: n of F-CONT-011
 * @v1x: a ReFS 1.1 or 1.2 volume (spec 016): metadata in 16 KiB blocks
 *	named by block number, no containers (F-V1X-004); @page_size is the
 *	block size, @clusters_per_page and @clusters_per_container are 0
 * @v1x_blocks: 1.x: the volume's metadata blocks, rounded down to a
 *	multiple of 4,096 (F-V1X-030)
 */
struct refs_vbr {
	u64 sectors;
	u32 sector_size;
	u32 cluster_size;
	u8 major;
	u8 minor;
	u32 flags;
	u16 csum_type;
	u64 serial;
	u64 container_size;
	bool cont_size_default;
	u16 vbr_len;
	u64 clusters;
	bool exact_clusters;
	u32 page_size;
	u32 clusters_per_page;
	u64 clusters_per_container;
	bool v1x;
	u64 v1x_blocks;
};

extern bool refs_vbr_any_container_size;

u16 refs_vbr_checksum(const u8 *vbr, size_t len);
int refs_vbr_parse(const u8 *sector, size_t len, u64 dev_size,
		   bool force_version, struct refs_vbr *v);
int refs_read_cluster(struct refs_dev *dev, const struct refs_vbr *v,
		      u64 lcn, void *buf);
int refs_read_v1x_block(struct refs_dev *dev, const struct refs_vbr *v,
			u64 block, void *buf);

#endif /* REFS_VBR_H */
