// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_part_test.c - KUnit-style tests of the partition table scanner
 * (spec 006 T001): GPT with 512- and 4096-byte sectors, the backup GPT,
 * MBR, fixed and dynamic VHD footers and every bound. Disks are built in
 * memory; a ReFS partition is a first sector with the VBR signature
 * (F-VBR-002, F-VBR-004) and versions (F-VBR-010, F-VBR-011). Userspace
 * only.
 */
#include <stdlib.h>
#include <string.h>

#include <kunit/test.h>

#include "refs_part.h"
#include "refs_format.h"
#include "refs_le.h"

#define MIB		(1024 * 1024)
#define DISK		(8 * MIB)

static void w16(u8 *p, u16 v)
{
	p[0] = v;
	p[1] = v >> 8;
}

static void w32(u8 *p, u32 v)
{
	w16(p, v);
	w16(p + 2, v >> 16);
}

static void w64(u8 *p, u64 v)
{
	w32(p, v);
	w32(p + 4, v >> 32);
}

static void wbe32(u8 *p, u32 v)
{
	p[0] = v >> 24;
	p[1] = v >> 16;
	p[2] = v >> 8;
	p[3] = v;
}

static void put_vbr(u8 *disk, u64 off, u8 minor)
{
	memcpy(disk + off + REFS_VBR_FSNAME_OFF, REFS_VBR_FSNAME,
	       REFS_VBR_FSNAME_LEN);
	memcpy(disk + off + REFS_VBR_SIG_OFF, REFS_VBR_SIG, 4);
	disk[off + REFS_VBR_MAJOR_OFF] = 3;
	disk[off + REFS_VBR_MINOR_OFF] = minor;
}

struct gpart {
	u64 first, last;	/* LBAs, inclusive */
	u32 slot;		/* entry index */
};

/* basic data type GUID as stored; any nonzero GUID would do */
static const u8 type_data[16] = {
	0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
	0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7
};

struct glayout {
	u32 ss;
	u32 nent;
	u32 esz;
	u64 ent_lba;		/* 0: the usual place */
};

/* One header at @lba with its entry array at @ent_lba */
static void put_gpt_copy(u8 *disk, u64 size, const struct glayout *g,
			 u64 lba, u64 alt, u64 ent_lba,
			 const struct gpart *p, u32 np)
{
	u32 ss = g->ss, arr = g->nent * g->esz, i;
	u8 *h = disk + lba * ss, *e = disk + ent_lba * ss;

	memset(e, 0, arr);
	for (i = 0; i < np; i++) {
		u8 *x = e + p[i].slot * g->esz;
		static const char name[] = "data";
		u32 k;

		memcpy(x, type_data, 16);
		x[16] = i + 1;		/* unique GUID */
		w64(x + 0x20, p[i].first);
		w64(x + 0x28, p[i].last);
		for (k = 0; name[k]; k++)
			w16(x + 0x38 + 2 * k, name[k]);
	}
	memset(h, 0, ss);
	memcpy(h, "EFI PART", 8);
	w32(h + 8, 0x10000);
	w32(h + 0x0C, 92);
	w64(h + 0x18, lba);
	w64(h + 0x20, alt);
	w64(h + 0x28, 34);
	w64(h + 0x30, size / ss - 34);
	w64(h + 0x48, ent_lba);
	w32(h + 0x50, g->nent);
	w32(h + 0x54, g->esz);
	w32(h + 0x58, refs_part_crc32(0, e, arr));
	w32(h + 0x10, refs_part_crc32(0, h, 92));
}

static void put_gpt(u8 *disk, u64 size, const struct glayout *g,
		    const struct gpart *p, u32 np)
{
	u64 last = size / g->ss - 1;
	u32 arr_sect = (g->nent * g->esz + g->ss - 1) / g->ss;

	memset(disk, 0, 512);
	disk[0x1BE + 4] = 0xEE;
	w32(disk + 0x1BE + 8, 1);
	w32(disk + 0x1BE + 12, 0xFFFFFFFF);
	disk[510] = 0x55;
	disk[511] = 0xAA;
	put_gpt_copy(disk, size, g, 1, last, g->ent_lba ? g->ent_lba : 2, p,
		     np);
	put_gpt_copy(disk, size, g, last, 1, last - arr_sect, p, np);
}

static struct refs_disk *scan(struct kunit *test, const u8 *disk, u64 size,
			      int *ret)
{
	struct refs_disk *d = malloc(sizeof(*d));
	struct refs_dev *dev = NULL;

	KUNIT_ASSERT_NOT_NULL(test, d);
	KUNIT_ASSERT_EQ(test, refs_memdev_create(disk, size, &dev), 0);
	*ret = refs_part_scan(dev, d);
	refs_dev_put(dev);
	return d;
}

static const struct glayout g512 = { .ss = 512, .nent = 128, .esz = 128 };
static const struct glayout g4k = { .ss = 4096, .nent = 128, .esz = 128 };
static const struct gpart two512[] = {
	{ .first = 2048, .last = 4095, .slot = 0 },
	{ .first = 4096, .last = 8191, .slot = 2 },
};

static u8 *gpt_disk512(void)
{
	u8 *disk = calloc(1, DISK);

	put_gpt(disk, DISK, &g512, two512, 2);
	put_vbr(disk, 2048 * 512, 14);
	return disk;
}

static void expect_two512(struct kunit *test, const struct refs_disk *d)
{
	KUNIT_EXPECT_EQ(test, d->scheme, REFS_PART_GPT);
	KUNIT_EXPECT_EQ(test, d->sector, 512);
	KUNIT_ASSERT_EQ(test, d->count, 2);
	KUNIT_EXPECT_EQ(test, d->part[0].num, 1);
	KUNIT_EXPECT_EQ(test, d->part[0].start, MIB);
	KUNIT_EXPECT_EQ(test, d->part[0].size, MIB);
	KUNIT_EXPECT_TRUE(test, d->part[0].refs);
	KUNIT_EXPECT_EQ(test, d->part[0].major, 3);
	KUNIT_EXPECT_EQ(test, d->part[0].minor, 14);
	KUNIT_EXPECT_EQ(test, d->part[0].name_len, 4);
	KUNIT_EXPECT_MEMEQ(test, d->part[0].type_guid, type_data, 16);
	KUNIT_EXPECT_EQ(test, d->part[1].num, 3);
	KUNIT_EXPECT_EQ(test, d->part[1].start, 2 * MIB);
	KUNIT_EXPECT_FALSE(test, d->part[1].refs);
}

static void crc32_vector(struct kunit *test)
{
	KUNIT_EXPECT_EQ(test, refs_part_crc32(0, "123456789", 9), 0xCBF43926);
	KUNIT_EXPECT_EQ(test, refs_part_crc32(refs_part_crc32(0, "1234", 4),
					      "56789", 5), 0xCBF43926);
}

static void gpt_512(struct kunit *test)
{
	u8 *disk = gpt_disk512();
	struct refs_disk *d;
	int ret;

	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	expect_two512(test, d);
	KUNIT_EXPECT_FALSE(test, d->gpt_backup);
	KUNIT_EXPECT_FALSE(test, d->vhd);
	free(d);
	free(disk);
}

static void gpt_4096(struct kunit *test)
{
	static const struct gpart p[] = { { .first = 256, .last = 511 } };
	u8 *disk = calloc(1, DISK);
	struct refs_disk *d;
	int ret;

	put_gpt(disk, DISK, &g4k, p, 1);
	put_vbr(disk, 256 * 4096, 14);
	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	KUNIT_EXPECT_EQ(test, d->scheme, REFS_PART_GPT);
	KUNIT_EXPECT_EQ(test, d->sector, 4096);
	KUNIT_ASSERT_EQ(test, d->count, 1);
	KUNIT_EXPECT_EQ(test, d->part[0].start, MIB);
	KUNIT_EXPECT_EQ(test, d->part[0].size, MIB);
	KUNIT_EXPECT_TRUE(test, d->part[0].refs);
	free(d);
	free(disk);
}

static void gpt_backup(struct kunit *test)
{
	u8 *disk = gpt_disk512();
	struct refs_disk *d;
	int ret;

	disk[512 + 0x30] ^= 1;		/* primary header CRC now wrong */
	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	expect_two512(test, d);
	KUNIT_EXPECT_TRUE(test, d->gpt_backup);
	free(d);

	/* primary entry array damaged: also the backup */
	free(disk);
	disk = gpt_disk512();
	disk[2 * 512 + 0x20] ^= 1;
	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	KUNIT_EXPECT_TRUE(test, d->gpt_backup);
	free(d);
	free(disk);
}

static void gpt_both_damaged(struct kunit *test)
{
	u8 *disk = gpt_disk512();
	struct refs_disk *d;
	int ret;

	disk[512 + 0x30] ^= 1;
	disk[DISK - 512 + 0x30] ^= 1;
	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, -EUCLEAN);
	free(d);

	/* without the protective MBR the "EFI PART" header still decides */
	disk[0x1BE + 4] = 0;
	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, -EUCLEAN);
	free(d);
	free(disk);
}

/* Each layout is refused in both copies (they share the layout) */
static void gpt_bounds(struct kunit *test)
{
	static const struct glayout bad[] = {
		{ .ss = 512, .nent = 129, .esz = 128 },	/* too many */
		{ .ss = 512, .nent = 128, .esz = 100 },	/* entry size */
		{ .ss = 512, .nent = 16, .esz = 1024 },	/* entry too big */
		{ .ss = 512, .nent = 128, .esz = 128, .ent_lba = 1 },
	};
	static const struct gpart outside[] = {
		{ .first = 2048, .last = DISK / 512 },	/* beyond the disk */
	};
	static const struct gpart reversed[] = {
		{ .first = 4096, .last = 2048 },
	};
	struct refs_disk *d;
	u32 i;
	int ret;

	for (i = 0; i < ARRAY_SIZE(bad); i++) {
		u8 *disk = calloc(1, DISK);

		put_gpt(disk, DISK, &bad[i], two512, 1);
		if (bad[i].ent_lba == 1)	/* entries over the header */
			disk[DISK - 512 + 0x30] ^= 1;	/* and no backup */
		d = scan(test, disk, DISK, &ret);
		KUNIT_EXPECT_EQ_MSG(test, ret, -EUCLEAN, "layout %u", i);
		free(d);
		free(disk);
	}
	for (i = 0; i < 2; i++) {
		u8 *disk = calloc(1, DISK);

		put_gpt(disk, DISK, &g512, i ? reversed : outside, 1);
		d = scan(test, disk, DISK, &ret);
		KUNIT_EXPECT_EQ(test, ret, -EUCLEAN);
		free(d);
		free(disk);
	}
}

static void put_mbr(u8 *disk, u32 slot, u8 type, u32 start, u32 len)
{
	u8 *e = disk + 0x1BE + 16 * slot;

	e[4] = type;
	w32(e + 8, start);
	w32(e + 12, len);
	disk[510] = 0x55;
	disk[511] = 0xAA;
}

static void mbr_basic(struct kunit *test)
{
	u8 *disk = calloc(1, DISK);
	struct refs_disk *d;
	int ret;

	put_mbr(disk, 0, 0x07, 2048, 2048);
	put_mbr(disk, 2, 0x0F, 4096, 4096);	/* extended: listed only */
	put_vbr(disk, 2048 * 512, 7);
	disk[0x1BE] = 0x80;
	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	KUNIT_EXPECT_EQ(test, d->scheme, REFS_PART_MBR);
	KUNIT_ASSERT_EQ(test, d->count, 2);
	KUNIT_EXPECT_EQ(test, d->part[0].num, 1);
	KUNIT_EXPECT_EQ(test, d->part[0].mbr_type, 0x07);
	KUNIT_EXPECT_TRUE(test, d->part[0].refs);
	KUNIT_EXPECT_EQ(test, d->part[0].minor, 7);
	KUNIT_EXPECT_EQ(test, d->part[1].num, 3);
	KUNIT_EXPECT_TRUE(test, d->part[1].extended);
	KUNIT_EXPECT_FALSE(test, d->part[1].refs);
	free(d);
	free(disk);
}

static void mbr_4096(struct kunit *test)
{
	u8 *disk = calloc(1, DISK);
	struct refs_disk *d;
	int ret;

	put_mbr(disk, 0, 0x07, 256, 256);	/* 4096-byte units */
	put_vbr(disk, 256 * 4096, 14);
	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	KUNIT_EXPECT_EQ(test, d->sector, 4096);
	KUNIT_ASSERT_EQ(test, d->count, 1);
	KUNIT_EXPECT_EQ(test, d->part[0].start, MIB);
	KUNIT_EXPECT_TRUE(test, d->part[0].refs);
	free(d);
	free(disk);
}

static void mbr_refusals(struct kunit *test)
{
	u8 *disk = calloc(1, DISK);
	struct refs_disk *d;
	int ret;

	put_mbr(disk, 0, 0x07, 2048, DISK / 512);	/* past the end */
	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, -EUCLEAN);
	free(d);

	/* a status byte other than 0 or 0x80: not an MBR at all */
	put_mbr(disk, 0, 0x07, 2048, 2048);
	disk[0x1BE] = 0x12;
	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	KUNIT_EXPECT_EQ(test, d->scheme, REFS_PART_NONE);
	KUNIT_EXPECT_EQ(test, d->count, 0);
	free(d);

	/* no signature, nothing: none, no partitions */
	memset(disk, 0, 512);
	d = scan(test, disk, DISK, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	KUNIT_EXPECT_EQ(test, d->count, 0);
	free(d);
	free(disk);
}

static void bare_volume(struct kunit *test)
{
	u8 *disk = calloc(1, MIB);
	struct refs_disk *d;
	int ret;

	put_vbr(disk, 0, 4);
	d = scan(test, disk, MIB, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	KUNIT_EXPECT_EQ(test, d->scheme, REFS_PART_NONE);
	KUNIT_ASSERT_EQ(test, d->count, 1);
	KUNIT_EXPECT_EQ(test, d->part[0].num, 1);
	KUNIT_EXPECT_EQ(test, d->part[0].start, 0);
	KUNIT_EXPECT_EQ(test, d->part[0].size, MIB);
	KUNIT_EXPECT_EQ(test, d->part[0].minor, 4);
	free(d);
	free(disk);

	/* shorter than a sector: nothing */
	disk = calloc(1, 100);
	d = scan(test, disk, 100, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	KUNIT_EXPECT_EQ(test, d->count, 0);
	free(d);
	free(disk);
}

static void put_footer(u8 *f, u32 type)
{
	u32 sum = 0, i;

	memset(f, 0, 512);
	memcpy(f, "conectix", 8);
	wbe32(f + 0x3C, type);
	for (i = 0; i < 512; i++)
		sum += f[i];
	wbe32(f + 0x40, ~sum);
}

static void vhd_footer(struct kunit *test)
{
	u8 *disk = calloc(1, DISK + 512);
	struct refs_disk *d;
	int ret;

	put_gpt(disk, DISK, &g512, two512, 2);
	put_vbr(disk, 2048 * 512, 14);
	disk[512 + 0x30] ^= 1;	/* the backup must be found before the footer */
	put_footer(disk + DISK, 2);
	d = scan(test, disk, DISK + 512, &ret);
	KUNIT_EXPECT_EQ(test, ret, 0);
	KUNIT_EXPECT_TRUE(test, d->vhd);
	KUNIT_EXPECT_EQ(test, d->size, DISK);
	KUNIT_EXPECT_TRUE(test, d->gpt_backup);
	expect_two512(test, d);
	free(d);

	/* a wrong footer checksum: not a VHD, so no backup GPT is found */
	disk[DISK + 0x41] ^= 1;
	d = scan(test, disk, DISK + 512, &ret);
	KUNIT_EXPECT_EQ(test, ret, -EUCLEAN);
	KUNIT_EXPECT_FALSE(test, d->vhd);
	free(d);

	put_footer(disk + DISK, 3);		/* dynamic */
	d = scan(test, disk, DISK + 512, &ret);
	KUNIT_EXPECT_EQ(test, ret, -EOPNOTSUPP);
	free(d);
	put_footer(disk + DISK, 4);		/* differencing */
	d = scan(test, disk, DISK + 512, &ret);
	KUNIT_EXPECT_EQ(test, ret, -EOPNOTSUPP);
	free(d);
	free(disk);
}

static struct kunit_case refs_part_test_cases[] = {
	KUNIT_CASE(crc32_vector),
	KUNIT_CASE(gpt_512),
	KUNIT_CASE(gpt_4096),
	KUNIT_CASE(gpt_backup),
	KUNIT_CASE(gpt_both_damaged),
	KUNIT_CASE(gpt_bounds),
	KUNIT_CASE(mbr_basic),
	KUNIT_CASE(mbr_4096),
	KUNIT_CASE(mbr_refusals),
	KUNIT_CASE(bare_volume),
	KUNIT_CASE(vhd_footer),
	{}
};

static struct kunit_suite refs_part_test_suite = {
	.name = "refs_part",
	.test_cases = refs_part_test_cases,
};

kunit_test_suite(refs_part_test_suite);
