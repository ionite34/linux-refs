// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_part.c - partition tables of disk images for the tools (spec 006
 * FR-010 to FR-013, plan "Partitions"). Userspace only.
 *
 * Order: a fixed VHD footer is taken off the end first; ReFS at offset 0
 * (a partition image or a partition device) is used as it is; else a GPT
 * with 512- or 4096-byte sectors (the backup header at the last LBA when
 * the primary is damaged); else an MBR (four primary entries). The
 * partition tables follow the public UEFI and MBR layouts and the fixed
 * VHD footer the public VHD layout; none of this is ReFS format knowledge.
 * A partition holds ReFS only when its first sector carries the VBR
 * signature (F-VBR-002, F-VBR-004), never by its type.
 */
#include <stdlib.h>
#include <string.h>

#include "refs_part.h"
#include "refs_format.h"
#include "refs_le.h"
#include "refs_util.h"

#define SECTOR_MIN		512
#define SECTOR_MAX		4096

/* MBR (classic layout) */
#define MBR_SIG_OFF		510
#define MBR_TABLE_OFF		0x1BE
#define MBR_ENTRY_LEN		16
#define MBR_ENTRIES		4
#define MBR_TYPE_GPT		0xEE
#define MBR_STATUS_ACTIVE	0x80

/* GPT header and entry (UEFI) */
#define GPT_SIG			"EFI PART"
#define GPT_HDR_MIN		92
#define GPT_HSIZE_OFF		0x0C
#define GPT_HCRC_OFF		0x10
#define GPT_MY_LBA_OFF		0x18
#define GPT_FIRST_OFF		0x28
#define GPT_LAST_OFF		0x30
#define GPT_ENT_LBA_OFF		0x48
#define GPT_ENT_NUM_OFF		0x50
#define GPT_ENT_SIZE_OFF	0x54
#define GPT_ENT_CRC_OFF		0x58
#define GPT_ENT_MIN		128
#define GPT_ENT_MAX		512
#define GPT_E_FIRST_OFF		0x20
#define GPT_E_LAST_OFF		0x28
#define GPT_E_NAME_OFF		0x38

/* fixed VHD footer (VHD specification) */
#define VHD_FOOTER_LEN		512
#define VHD_COOKIE		"conectix"
#define VHD_TYPE_OFF		0x3C	/* u32 big-endian */
#define VHD_CSUM_OFF		0x40	/* u32 big-endian */
#define VHD_TYPE_FIXED		2
#define VHD_TYPE_DYNAMIC	3
#define VHD_TYPE_DIFF		4

static u32 crc32_table[256];

__attribute__((constructor)) static void crc32_init(void)
{
	u32 i, k, c;

	for (i = 0; i < 256; i++) {
		c = i;
		for (k = 0; k < 8; k++)
			c = c & 1 ? (c >> 1) ^ 0xEDB88320 : c >> 1;
		crc32_table[i] = c;
	}
}

/**
 * refs_part_crc32() - CRC-32 (IEEE 802.3, reflected) as used by GPT
 * @crc: previous value, 0 to start
 * @buf: data
 * @len: length in bytes
 *
 * Return: the updated CRC.
 */
u32 refs_part_crc32(u32 crc, const void *buf, size_t len)
{
	const u8 *p = buf;

	crc = ~crc;
	while (len--)
		crc = crc32_table[(crc ^ *p++) & 0xff] ^ (crc >> 8);
	return ~crc;
}

const char *refs_part_scheme_name(enum refs_part_scheme s)
{
	switch (s) {
	case REFS_PART_MBR:
		return "mbr";
	case REFS_PART_GPT:
		return "gpt";
	default:
		return "none";
	}
}

static u32 be32(const u8 *p)
{
	return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

/* The VBR signature check of F-VBR-002 and F-VBR-004, versions as stored */
static int check_refs(struct refs_dev *dev, struct refs_part *p)
{
	u8 s[SECTOR_MIN];
	int ret;

	p->refs = false;
	if (p->size < SECTOR_MIN)
		return 0;
	ret = refs_dev_read(dev, p->start, s, sizeof(s));
	if (ret)
		return ret;
	if (memcmp(s + REFS_VBR_FSNAME_OFF, REFS_VBR_FSNAME,
		   REFS_VBR_FSNAME_LEN) ||
	    memcmp(s + REFS_VBR_SIG_OFF, REFS_VBR_SIG, 4))
		return 0;
	p->refs = true;
	p->major = s[REFS_VBR_MAJOR_OFF];
	p->minor = s[REFS_VBR_MINOR_OFF];
	return 0;
}

/*
 * A fixed VHD's footer is the last 512 bytes and not part of the disk.
 * A footer with a wrong checksum is not taken for one (the bytes are then
 * part of a raw image); dynamic and differencing VHDs are refused (FR-013).
 */
static int check_vhd(struct refs_dev *dev, struct refs_disk *d)
{
	u8 f[VHD_FOOTER_LEN];
	u32 sum = 0, i;
	int ret;

	if (dev->size < 2 * VHD_FOOTER_LEN)
		return 0;
	ret = refs_dev_read(dev, dev->size - VHD_FOOTER_LEN, f, sizeof(f));
	if (ret)
		return ret;
	if (memcmp(f, VHD_COOKIE, 8))
		return 0;
	for (i = 0; i < VHD_FOOTER_LEN; i++)
		if (i < VHD_CSUM_OFF || i >= VHD_CSUM_OFF + 4)
			sum += f[i];
	if (~sum != be32(f + VHD_CSUM_OFF))
		return 0;
	switch (be32(f + VHD_TYPE_OFF)) {
	case VHD_TYPE_FIXED:
		d->size = dev->size - VHD_FOOTER_LEN;
		d->vhd = true;
		return 0;
	case VHD_TYPE_DYNAMIC:
	case VHD_TYPE_DIFF:
		return -EOPNOTSUPP;
	}
	return 0;
}

/*
 * One GPT header at @lba with sector size @ss and its entry array. Every
 * field that places something is checked against the disk; -EUCLEAN for
 * anything wrong, so that the caller can try the backup.
 */
static int read_gpt(struct refs_dev *dev, struct refs_disk *d, u32 ss, u64 lba)
{
	u64 nsect = d->size / ss, first, last, ent_lba, arr_sect;
	u32 hsize, n, esz, i, crc, arr_len;
	u8 h[SECTOR_MAX], *arr;
	int ret;

	if (lba >= nsect)
		return -REFS_EFSCORRUPTED;
	ret = refs_dev_read(dev, lba * ss, h, ss);
	if (ret)
		return ret;
	if (memcmp(h, GPT_SIG, 8))
		return -REFS_EFSCORRUPTED;
	hsize = refs_le32(h + GPT_HSIZE_OFF);
	if (hsize < GPT_HDR_MIN || hsize > ss)
		return -REFS_EFSCORRUPTED;
	crc = refs_le32(h + GPT_HCRC_OFF);
	memset(h + GPT_HCRC_OFF, 0, 4);
	if (refs_part_crc32(0, h, hsize) != crc)
		return -REFS_EFSCORRUPTED;
	first = refs_le64(h + GPT_FIRST_OFF);
	last = refs_le64(h + GPT_LAST_OFF);
	ent_lba = refs_le64(h + GPT_ENT_LBA_OFF);
	n = refs_le32(h + GPT_ENT_NUM_OFF);
	esz = refs_le32(h + GPT_ENT_SIZE_OFF);
	if (refs_le64(h + GPT_MY_LBA_OFF) != lba || first > last ||
	    last >= nsect || n > REFS_PART_MAX ||
	    (esz != 128 && esz != 256 && esz != GPT_ENT_MAX))
		return -REFS_EFSCORRUPTED;
	arr_len = n * esz;
	arr_sect = (arr_len + ss - 1) / ss;
	/* the array may not hold LBA 0 or the header, and lies inside */
	if (ent_lba < 1 || ent_lba > nsect || arr_sect > nsect - ent_lba ||
	    (lba >= ent_lba && lba < ent_lba + arr_sect))
		return -REFS_EFSCORRUPTED;
	arr = malloc(arr_len ? arr_len : 1);
	if (!arr)
		return -ENOMEM;
	ret = arr_len ? refs_dev_read(dev, ent_lba * ss, arr, arr_len) : 0;
	if (!ret && refs_part_crc32(0, arr, arr_len) !=
		    refs_le32(h + GPT_ENT_CRC_OFF))
		ret = -REFS_EFSCORRUPTED;
	d->count = 0;
	for (i = 0; !ret && i < n; i++) {
		static const u8 zero[16];
		const u8 *e = arr + (size_t)i * esz;
		struct refs_part *p = &d->part[d->count];
		u64 s = refs_le64(e + GPT_E_FIRST_OFF);
		u64 l = refs_le64(e + GPT_E_LAST_OFF);

		if (!memcmp(e, zero, 16))
			continue;
		if (s > l || l >= nsect) {
			ret = -REFS_EFSCORRUPTED;
			break;
		}
		memset(p, 0, sizeof(*p));
		p->num = i + 1;
		p->start = s * ss;
		p->size = (l - s + 1) * ss;
		memcpy(p->type_guid, e, 16);
		memcpy(p->name, e + GPT_E_NAME_OFF, sizeof(p->name));
		while (p->name_len < REFS_PART_NAME_UNITS &&
		       refs_le16(p->name + 2 * p->name_len))
			p->name_len++;
		d->count++;
	}
	free(arr);
	if (ret) {
		d->count = 0;
		return ret;
	}
	d->scheme = REFS_PART_GPT;
	d->sector = ss;
	return 0;
}

static const u32 sector_sizes[] = { SECTOR_MIN, SECTOR_MAX };

/* Primary for both sector sizes, then the backup for both */
static int scan_gpt(struct refs_dev *dev, struct refs_disk *d)
{
	int ret = -REFS_EFSCORRUPTED;
	u32 i;

	for (i = 0; i < ARRAY_SIZE(sector_sizes); i++) {
		ret = read_gpt(dev, d, sector_sizes[i], 1);
		if (ret != -REFS_EFSCORRUPTED)
			return ret;
	}
	for (i = 0; i < ARRAY_SIZE(sector_sizes); i++) {
		u64 nsect = d->size / sector_sizes[i];

		if (nsect < 3)
			continue;
		ret = read_gpt(dev, d, sector_sizes[i], nsect - 1);
		if (!ret)
			d->gpt_backup = true;
		if (ret != -REFS_EFSCORRUPTED)
			return ret;
	}
	return ret;
}

/*
 * Four primary entries in units of @ss: -EINVAL when the status bytes say
 * this is not an MBR, -EUCLEAN for an entry outside the disk.
 */
static int read_mbr(const u8 *s, struct refs_disk *d, u32 ss)
{
	u64 nsect = d->size / ss;
	u32 i;

	d->count = 0;
	for (i = 0; i < MBR_ENTRIES; i++) {
		const u8 *e = s + MBR_TABLE_OFF + i * MBR_ENTRY_LEN;
		struct refs_part *p = &d->part[d->count];
		u64 start = refs_le32(e + 8), len = refs_le32(e + 12);

		if (e[0] && e[0] != MBR_STATUS_ACTIVE)
			return -EINVAL;
		if (!e[4] || !len)
			continue;
		if (!start || start > nsect || len > nsect - start)
			return -REFS_EFSCORRUPTED;
		memset(p, 0, sizeof(*p));
		p->num = i + 1;
		p->start = start * ss;
		p->size = len * ss;
		p->mbr_type = e[4];
		p->extended = e[4] == 0x05 || e[4] == 0x0F || e[4] == 0x85;
		d->count++;
	}
	d->scheme = REFS_PART_MBR;
	d->sector = ss;
	return 0;
}

static int check_all(struct refs_dev *dev, struct refs_disk *d, u32 *nrefs)
{
	u32 i;
	int ret;

	*nrefs = 0;
	for (i = 0; i < d->count; i++) {
		if (d->part[i].extended)
			continue;
		ret = check_refs(dev, &d->part[i]);
		if (ret)
			return ret;
		*nrefs += d->part[i].refs;
	}
	return 0;
}

/**
 * refs_part_scan() - find the partitions of a disk image or device
 * @dev: the whole file or device (not consumed)
 * @d: receives the result
 *
 * Return: 0 (also when nothing is recognised: scheme none, count 0),
 * -EOPNOTSUPP for a dynamic or differencing VHD, -EUCLEAN for a damaged
 * table (a GPT whose primary and backup both fail, or an MBR entry
 * outside the disk), -EIO or -ENOMEM.
 */
int refs_part_scan(struct refs_dev *dev, struct refs_disk *d)
{
	u8 s[SECTOR_MIN];
	bool gpt_sign = false;
	u32 nrefs, i;
	int ret;

	memset(d, 0, sizeof(*d));
	d->size = dev->size;
	d->sector = SECTOR_MIN;
	ret = check_vhd(dev, d);
	if (ret)
		return ret;
	if (d->size < SECTOR_MIN)
		return 0;

	/* ReFS at offset 0: a partition image or a partition device */
	d->part[0].num = 1;
	d->part[0].size = d->size;
	ret = check_refs(dev, &d->part[0]);
	if (ret)
		return ret;
	if (d->part[0].refs) {
		d->count = 1;
		return 0;
	}
	memset(&d->part[0], 0, sizeof(d->part[0]));

	ret = refs_dev_read(dev, 0, s, sizeof(s));
	if (ret)
		return ret;
	for (i = 0; i < MBR_ENTRIES; i++)
		if (s[MBR_TABLE_OFF + i * MBR_ENTRY_LEN + 4] == MBR_TYPE_GPT)
			gpt_sign = true;
	ret = scan_gpt(dev, d);
	if (!ret)
		return check_all(dev, d, &nrefs);
	if (ret != -REFS_EFSCORRUPTED)
		return ret;
	/* a damaged GPT is never read as an MBR */
	for (i = 0; !gpt_sign && i < ARRAY_SIZE(sector_sizes); i++) {
		u8 h[8];

		if ((u64)2 * sector_sizes[i] <= d->size &&
		    !refs_dev_read(dev, sector_sizes[i], h, sizeof(h)) &&
		    !memcmp(h, GPT_SIG, 8))
			gpt_sign = true;
	}
	if (gpt_sign)
		return -REFS_EFSCORRUPTED;

	if (s[MBR_SIG_OFF] != 0x55 || s[MBR_SIG_OFF + 1] != 0xAA)
		return 0;
	/* 512-byte units first; 4096 only when that finds ReFS and 512 not */
	ret = read_mbr(s, d, SECTOR_MIN);
	if (!ret)
		ret = check_all(dev, d, &nrefs);
	if (!ret && !nrefs && d->count) {
		struct refs_disk *alt = malloc(sizeof(*alt));
		u32 n4 = 0;

		if (!alt)
			return -ENOMEM;
		memcpy(alt, d, sizeof(*alt));
		if (!read_mbr(s, alt, SECTOR_MAX) &&
		    !check_all(dev, alt, &n4) && n4)
			memcpy(d, alt, sizeof(*d));
		free(alt);
	}
	if (ret == -EINVAL) {
		/* not an MBR after all (a boot sector of something else) */
		memset(d->part, 0, sizeof(d->part));
		d->count = 0;
		d->scheme = REFS_PART_NONE;
		d->sector = SECTOR_MIN;
		return 0;
	}
	return ret;
}
