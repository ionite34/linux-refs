/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_part.h - partition tables of disk images for the tools: fixed VHD
 * footer, GPT and MBR with 512- or 4096-byte sectors (spec 006 FR-010 to
 * FR-013). Userspace only. The layouts are the public UEFI, MBR and VHD
 * ones; a partition is ReFS only by its VBR signature (F-VBR-002,
 * F-VBR-004).
 */
#ifndef REFS_PART_H
#define REFS_PART_H

#include "refs_shim.h"

#define REFS_PART_MAX		128	/* GPT entries we accept */
#define REFS_PART_NAME_UNITS	36	/* GPT partition name, UTF-16 units */

/**
 * struct refs_part - one partition (or the whole device when it holds ReFS
 * at offset 0)
 * @num: number, 1-based: the slot of the MBR entry or GPT entry, as Linux
 *	numbers them; 1 for a bare volume
 * @start: offset in bytes
 * @size: length in bytes
 * @mbr_type: MBR partition type (0 for GPT and bare volumes)
 * @extended: an MBR extended partition (listed, not followed)
 * @type_guid: GPT partition type GUID as stored (zero otherwise)
 * @name: GPT partition name, UTF-16LE as stored
 * @name_len: length of @name in code units
 * @refs: the first sector carries the ReFS VBR signature
 * @major: ReFS major version from that VBR (F-VBR-010)
 * @minor: ReFS minor version from that VBR (F-VBR-011)
 */
struct refs_part {
	u32 num;
	u64 start;
	u64 size;
	u8 mbr_type;
	bool extended;
	u8 type_guid[16];
	u8 name[2 * REFS_PART_NAME_UNITS];
	u16 name_len;
	bool refs;
	u8 major;
	u8 minor;
};

enum refs_part_scheme {
	REFS_PART_NONE,		/* no table: ReFS at offset 0, or nothing */
	REFS_PART_MBR,
	REFS_PART_GPT,
};

/**
 * struct refs_disk - what refs_part_scan() found
 * @size: disk size in bytes (without a VHD footer)
 * @vhd: the image is a fixed VHD (its footer is not part of the disk)
 * @scheme: partition table kind
 * @sector: sector size of the table (512 or 4096; 512 without a table)
 * @gpt_backup: the primary GPT was damaged and the backup was used
 * @count: number of entries in @part
 * @part: the partitions in table order
 */
struct refs_disk {
	u64 size;
	bool vhd;
	enum refs_part_scheme scheme;
	u32 sector;
	bool gpt_backup;
	u32 count;
	struct refs_part part[REFS_PART_MAX];
};

const char *refs_part_scheme_name(enum refs_part_scheme s);
u32 refs_part_crc32(u32 crc, const void *buf, size_t len);
int refs_part_scan(struct refs_dev *dev, struct refs_disk *d);

#endif /* REFS_PART_H */
