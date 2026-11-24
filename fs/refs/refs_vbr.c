// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_vbr.c - volume boot record checks and geometry (spec 003 FR-010 to
 * FR-013).
 */
#include "refs_format.h"
#include "refs_le.h"
#include "refs_util.h"
#include "refs_vbr.h"

/**
 * refs_vbr_checksum() - compute the VBR checksum
 * @vbr: the VBR
 * @len: VBR length (at least REFS_VBR_MIN_LEN)
 *
 * For each byte from offset 3 to @len - 1, skipping the checksum field:
 * rotate the 16-bit value right by one, then add the byte (F-VBR-019).
 *
 * Return: the checksum.
 */
u16 refs_vbr_checksum(const u8 *vbr, size_t len)
{
	u16 sum = 0;
	size_t i;

	for (i = REFS_VBR_CSUM_START; i < len; i++) {
		if (i == REFS_VBR_CSUM_OFF || i == REFS_VBR_CSUM_OFF + 1)
			continue;
		sum = (u16)((sum >> 1) | (sum << 15));
		sum = (u16)(sum + vbr[i]);
	}
	return sum;
}

/*
 * ReFS 1.1 and 1.2 (spec 016 T001; 1.1 like 1.2, T014: Q-017, F-V1X-024,
 * F-V1X-027): the version from +0x28/+0x29
 * (F-V1X-029, F-V1X-040: the flags, FSRS, +0x2A and +0x40 change nothing);
 * 512-byte sectors and 64 KiB clusters, the only size Windows formats
 * (F-V1X-003; the driver would take others, F-V1X-029, but nothing about
 * them is verified, so they are refused); the volume no longer than the
 * partition rounded down to 64 MiB (F-V1X-029); metadata in 16 KiB
 * blocks, the block count rounded down to 4,096 (F-V1X-004, F-V1X-030); no
 * containers. 1.x has no verified 4096-byte-sector form.
 */
static int parse_v1x(struct refs_vbr *v, u32 spc, u64 dev_size)
{
	u64 bytes;

	if (v->minor != REFS_MINOR_V11 && v->minor != REFS_MINOR_V12) {
		refs_err("ReFS version %u.%u not supported", v->major, v->minor);
		return -EOPNOTSUPP;
	}
	if (v->sector_size != REFS_VBR_SECTOR_SIZE || spc != REFS_VBR_SPC_64K) {
		refs_err("ReFS 1.x with %u-byte sectors and %u sectors per cluster not supported",
			 v->sector_size, spc);
		return -EOPNOTSUPP;
	}
	v->cluster_size = spc * v->sector_size;
	if (!v->sectors || v->sectors > U64_MAX / v->sector_size) {
		refs_err("volume length of %llu sectors is invalid",
			 (unsigned long long)v->sectors);
		return -REFS_EFSCORRUPTED;
	}
	bytes = v->sectors * v->sector_size;
	if (bytes > (dev_size & ~(REFS_V1X_LEN_ROUND - 1))) {
		refs_err("volume (%llu bytes) is larger than the device (%llu) rounded down to 64 MiB",
			 (unsigned long long)bytes,
			 (unsigned long long)dev_size);
		return -REFS_EFSCORRUPTED;
	}
	v->v1x = true;
	v->clusters = bytes / v->cluster_size;
	v->exact_clusters = !(bytes % v->cluster_size);
	v->page_size = REFS_V1X_BLOCK_SIZE;
	v->v1x_blocks = bytes / REFS_V1X_BLOCK_SIZE /
			REFS_V1X_BLOCKS_ROUND * REFS_V1X_BLOCKS_ROUND;
	if (!v->v1x_blocks) {
		refs_err("volume of %llu bytes is too small", (unsigned long long)bytes);
		return -REFS_EFSCORRUPTED;
	}
	return 0;
}

/* 3.1 (Server 2016, spec 011, F-V31-011) and 3.4 to 3.14; not 3.2, 3.3 */
static bool version_supported(u8 major, u8 minor)
{
	return major == REFS_MAJOR &&
	       (minor == REFS_MINOR_31 ||
		(minor >= REFS_MINOR_MIN && minor <= REFS_MINOR_MAX));
}

/**
 * refs_vbr_parse() - check a VBR and derive the volume geometry
 * @sector: the first sector of the volume
 * @len: bytes in @sector (at least REFS_VBR_SECTOR_SIZE)
 * @dev_size: size of the device in bytes
 * @force_version: accept a major 3 version outside 3.4 to 3.14 (logged)
 * @v: result
 *
 * Nothing is logged for a device that is not ReFS at all (wrong name or
 * signature), so probing other filesystems stays quiet.
 *
 * Return: 0; -EINVAL when this is not a ReFS VBR (name, signature, length
 * or checksum, FR-010); -EOPNOTSUPP for a version or geometry that is not
 * supported (FR-011 to FR-013); -REFS_EFSCORRUPTED for impossible sizes.
 */
int refs_vbr_parse(const u8 *sector, size_t len, u64 dev_size,
		   bool force_version, struct refs_vbr *v)
{
	u32 spc;
	u64 bytes;

	if (len < REFS_VBR_SECTOR_SIZE ||
	    memcmp(sector + REFS_VBR_FSNAME_OFF, REFS_VBR_FSNAME,
		   REFS_VBR_FSNAME_LEN) ||
	    memcmp(sector + REFS_VBR_SIG_OFF, REFS_VBR_SIG, REFS_SIG_LEN))
		return -EINVAL;

	memset(v, 0, sizeof(*v));
	v->vbr_len = refs_le16(sector + REFS_VBR_LEN_OFF);
	if (v->vbr_len < REFS_VBR_MIN_LEN || v->vbr_len > REFS_VBR_SECTOR_SIZE) {
		refs_err("VBR length %u out of range", v->vbr_len);
		return -EINVAL;
	}
	if (!refs_csum_ok(refs_vbr_checksum(sector, v->vbr_len) ==
			  refs_le16(sector + REFS_VBR_CSUM_OFF))) {
		refs_err("VBR checksum mismatch");
		return -EINVAL;
	}

	v->sectors = refs_le64(sector + REFS_VBR_SECTORS_OFF);
	v->sector_size = refs_le32(sector + REFS_VBR_SECTOR_SIZE_OFF);
	spc = refs_le32(sector + REFS_VBR_SECT_PER_CLUS_OFF);
	v->major = sector[REFS_VBR_MAJOR_OFF];
	v->minor = sector[REFS_VBR_MINOR_OFF];
	v->flags = refs_le32(sector + REFS_VBR_FLAGS_OFF);
	v->csum_type = v->flags & REFS_VBR_FLAG_CSUM_TYPE ?
		       refs_le16(sector + REFS_VBR_CSUM_TYPE_OFF) :
		       REFS_CSUM_TYPE_DEFAULT;		/* F-FEAT-031 */
	v->serial = refs_le64(sector + REFS_VBR_SERIAL_OFF);
	v->container_size = refs_le64(sector + REFS_VBR_CONT_SIZE_OFF);

	/*
	 * FR-011: only the verified geometry (F-VBR-008, F-VBR-009): 512-byte
	 * sectors with 8 or 128 sectors per cluster; 4096-byte sectors with
	 * one sector per cluster on 3.14 (EXP-022) and with 1 or 16 on 3.1
	 * (EXP-089, EXP-090, F-V31-015); D on 3.4 and 3.7, so refused there,
	 * as 64 KiB clusters on 4096-byte sectors of 3.14 (never seen)
	 */
	if (v->sector_size == REFS_VBR_SECTOR_4KN) {
		bool v31 = v->major == REFS_MAJOR && v->minor == REFS_MINOR_31;

		if (!v31 && (v->major != REFS_MAJOR ||
			     v->minor < REFS_MINOR_4KN)) {
			refs_err("4096-byte sectors on ReFS %u.%u not supported",
				 v->major, v->minor);
			return -EOPNOTSUPP;
		}
		if (spc != REFS_VBR_SPC_4KN &&
		    !(v31 && spc == REFS_VBR_SPC_4KN_64K)) {
			refs_err("%u sectors per cluster not supported with 4096-byte sectors",
				 spc);
			return -EOPNOTSUPP;
		}
	} else if (v->sector_size != REFS_VBR_SECTOR_SIZE) {
		refs_err("sector size %u not supported", v->sector_size);
		return -EOPNOTSUPP;
	} else if (spc != REFS_VBR_SPC_4K && spc != REFS_VBR_SPC_64K) {
		refs_err("%u sectors per cluster not supported", spc);
		return -EOPNOTSUPP;
	}
	if (v->major == REFS_MAJOR_V1X)		/* spec 016 */
		return parse_v1x(v, spc, dev_size);
	v->cluster_size = spc * v->sector_size;

	/* FR-012: version (F-VBR-010, F-VBR-011) */
	if (!version_supported(v->major, v->minor)) {
		if (!force_version || v->major != REFS_MAJOR) {
			refs_err("ReFS version %u.%u not supported", v->major,
				 v->minor);
			return -EOPNOTSUPP;
		}
		refs_warn("ReFS version %u.%u accepted by force_version",
			  v->major, v->minor);
	}
	/*
	 * VBR flag 0x04 is not checked: volumes upgraded from 3.1 have it
	 * clear on 3.4, 3.7 and 3.14 and read normally (F-VBR-029, F-VBR-033)
	 */

	/*
	 * FR-013: container size from the VBR (F-VBR-016). 3.1 stores 0 and
	 * means 64 MiB (F-V31-004, spec 011 FR-002); a 0 on any other version
	 * stays refused (spec 011 clarification 1).
	 */
	if (!v->container_size && v->major == REFS_MAJOR &&
	    v->minor == REFS_MINOR_31) {
		v->container_size = REFS_CONT_SIZE_31;
		v->cont_size_default = true;
	}
	if (!v->container_size) {
		refs_err("container size is zero");
		return -EOPNOTSUPP;
	}
	if (v->container_size % v->cluster_size) {
		refs_err("container size %llu is not a multiple of the cluster size",
			 (unsigned long long)v->container_size);
		return -REFS_EFSCORRUPTED;
	}

	/* FR-010: volume length (F-VBR-007, F-VBR-025) */
	if (!v->sectors || v->sectors > U64_MAX / v->sector_size) {
		refs_err("volume length of %llu sectors is invalid",
			 (unsigned long long)v->sectors);
		return -REFS_EFSCORRUPTED;
	}
	bytes = v->sectors * v->sector_size;
	if (bytes > dev_size) {
		refs_err("volume (%llu bytes) is larger than the device (%llu)",
			 (unsigned long long)bytes,
			 (unsigned long long)dev_size);
		return -REFS_EFSCORRUPTED;
	}

	v->clusters = bytes / v->cluster_size;
	v->exact_clusters = !(bytes % v->cluster_size);
	/* the volume must at least hold the superblock (F-SUPB-002) */
	if (v->clusters <= REFS_SUPB_LCN) {
		refs_err("volume of %llu clusters is too small",
			 (unsigned long long)v->clusters);
		return -REFS_EFSCORRUPTED;
	}
	v->page_size = v->cluster_size == 4096 ? REFS_PAGE_SIZE_4K :
						 REFS_PAGE_SIZE_64K;
	v->clusters_per_page = v->page_size / v->cluster_size;
	v->clusters_per_container = v->container_size / v->cluster_size;
	return 0;
}

/**
 * refs_read_cluster() - read one cluster of the volume
 * @dev: the volume device
 * @v: geometry
 * @lcn: real cluster number, must lie inside the volume
 * @buf: buffer of v->cluster_size bytes
 *
 * Return: 0, -REFS_EFSCORRUPTED for an LCN outside the volume, or the
 * device's error.
 */
int refs_read_cluster(struct refs_dev *dev, const struct refs_vbr *v,
		      u64 lcn, void *buf)
{
	if (lcn >= v->clusters)
		return -REFS_EFSCORRUPTED;
	return refs_dev_read(dev, lcn * v->cluster_size, buf, v->cluster_size);
}

/**
 * refs_read_v1x_block() - read one 16 KiB metadata block of a 1.x volume
 * @dev: the volume device
 * @v: geometry of a 1.x volume
 * @block: block number (byte offset = block x 16 KiB, F-V1X-004)
 * @buf: buffer of v->page_size bytes
 *
 * Return: 0, -REFS_EFSCORRUPTED for a block outside the volume or a
 * volume that is not 1.x, or the device's error.
 */
int refs_read_v1x_block(struct refs_dev *dev, const struct refs_vbr *v,
			u64 block, void *buf)
{
	u64 bytes = v->sectors * v->sector_size;

	if (!v->v1x || block >= bytes / REFS_V1X_BLOCK_SIZE)
		return -REFS_EFSCORRUPTED;
	return refs_dev_read(dev, block * REFS_V1X_BLOCK_SIZE, buf,
			     REFS_V1X_BLOCK_SIZE);
}
