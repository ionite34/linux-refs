/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_img.h - virtual disk images opened directly by the tools (spec 021):
 * VHDX, dynamic and differencing VHD, qcow2, and the fixed VHD of spec
 * 006. Userspace only. The layouts come from the formats' public documents
 * ([MS-VHDX], the VHD Image Format Specification 1.0, QEMU's qcow2.rst);
 * none of this is ReFS format knowledge.
 *
 * The layer sits between the image file and the partition scan: it returns
 * a read-only device whose bytes are the virtual disk. Nothing is ever
 * written to an image, a parent or a backing file.
 */
#ifndef REFS_IMG_H
#define REFS_IMG_H

#include "refs_shim.h"

#define REFS_IMG_MAX_DEPTH	16	/* parents and backing files in a chain */
#define REFS_IMG_MAX_PARENTS	REFS_IMG_MAX_DEPTH

enum refs_img_format {
	REFS_IMG_RAW,		/* the file itself */
	REFS_IMG_VHD_FIXED,	/* raw data with a 512-byte VHD footer */
	REFS_IMG_VHD_DYNAMIC,
	REFS_IMG_VHD_DIFF,
	REFS_IMG_VHDX,		/* fixed or dynamic */
	REFS_IMG_VHDX_DIFF,
	REFS_IMG_QCOW2,
};

/**
 * struct refs_img_opts - how to open an image
 * @raw: read the file as it is (--raw): no detection
 * @parents: parent or backing files given by hand (--parent), outermost
 *	first: @parents[0] is the image's own parent, @parents[1] its
 *	parent's, and so on; NULL entries and @nparents 0 mean "find them"
 * @nparents: number of entries in @parents
 * @cache_bytes: budget for cached tables and bitmaps (0: the default)
 */
struct refs_img_opts {
	bool raw;
	const char *parents[REFS_IMG_MAX_PARENTS];
	u32 nparents;
	u64 cache_bytes;
};

/**
 * struct refs_img_info - what refs_img_open() found, for --partitions and
 *	messages
 * @format: the outermost image's format
 * @vsize: virtual disk size in bytes
 * @block: block or cluster size (0 for raw)
 * @lsector: logical sector size the image declares (0: not declared)
 * @depth: images in the chain, this one included
 * @chain: the formats of the chain, outermost first
 * @log_replayed: a VHDX log was applied in memory
 * @dirty: qcow2 dirty bit (refcounts not up to date; data is readable)
 * @compress: qcow2 compression type name ("deflate", "zstd") or NULL
 * @extended_l2: qcow2 extended L2 entries (subclusters)
 * @id: VHDX DataWriteGuid or VHD unique id (a child checks its parent by it)
 * @has_id: @id is set
 * @msg: on failure, why (a short text naming the feature or the field)
 */
struct refs_img_info {
	enum refs_img_format format;
	u64 vsize;
	u32 block;
	u32 lsector;
	u32 depth;
	enum refs_img_format chain[REFS_IMG_MAX_DEPTH];
	bool log_replayed;
	bool dirty;
	const char *compress;
	bool extended_l2;
	u8 id[16];
	bool has_id;
	char msg[256];
};

const char *refs_img_format_name(enum refs_img_format f);
int refs_img_open(const char *path, const struct refs_img_opts *opts,
		  struct refs_dev **out, struct refs_img_info *info);
int refs_img_open_dev(struct refs_dev *file, const char *path,
		      const struct refs_img_opts *opts, struct refs_dev **out,
		      struct refs_img_info *info);

#endif /* REFS_IMG_H */
