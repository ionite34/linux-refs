/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_img_int.h - what the image formats share inside the image layer
 * (spec 021). Not used outside refs_img.c, refs_vhdx.c, refs_vhd.c and
 * refs_qcow2.c.
 */
#ifndef REFS_IMG_INT_H
#define REFS_IMG_INT_H

#include <pthread.h>
#include <sys/types.h>

#include "refs_img.h"
#include "refs_util.h"

/* What one virtual range maps to */
enum img_kind {
	IMG_DATA,	/* bytes of the image file at @foff */
	IMG_ZERO,	/* zeros */
	IMG_PARENT,	/* the parent's (or backing file's) bytes; zeros without */
	IMG_COMP,	/* inside a compressed cluster (qcow2) */
};

/**
 * struct img_ext - one mapped range, from the virtual offset asked for
 * @kind: what it maps to
 * @len: bytes from the asked offset (at least 1, at most what was asked)
 * @foff: IMG_DATA: file offset of the asked virtual offset
 * @cbase: IMG_COMP: virtual offset where the compressed cluster starts
 * @coff: IMG_COMP: file offset of the compressed data
 * @clen: IMG_COMP: bytes of compressed data (an upper bound)
 */
struct img_ext {
	enum img_kind kind;
	u64 len;
	u64 foff;
	u64 cbase;
	u64 coff;
	u32 clen;
};

struct img;

/**
 * struct img_ops - one format
 * @map: map the virtual range [@voff, @voff + @maxlen) from its start;
 *	0, or a negative errno (-EIO for a damaged table entry)
 * @inflate: IMG_COMP only: decompress the cluster of @e into @out (one
 *	cluster, exactly)
 * @release: free the format state
 */
struct img_ops {
	int (*map)(struct img *im, u64 voff, u64 maxlen, struct img_ext *e);
	int (*inflate)(struct img *im, const struct img_ext *e, u8 *out);
	void (*release)(struct img *im);
};

/* Cached pages of the image file, for tables and bitmaps */
#define IMG_TC_PAGE	(64 * 1024)

struct img_tc_page {
	u64 off;	/* file offset, a multiple of IMG_TC_PAGE */
	u64 used;	/* last use, for the LRU */
	bool valid;
	u8 *data;
};

/*
 * One 4 KiB sector of a replayed VHDX log: data, or zeros when @data is
 * NULL; @seq is the order of application (a later one wins)
 */
struct img_ov_sector {
	u64 off;
	u8 *data;
	u32 seq;
};

/**
 * struct img - an opened image; @dev is what refs_img_open() returns
 * @dev: the virtual disk (dev.priv points back here)
 * @file: the image file (owned)
 * @fsize: bytes of the file that may be read (a replayed log may extend it;
 *	beyond the real file the bytes are zero)
 * @ops: the format
 * @fmt: format state
 * @parent: parent or backing device (owned), NULL for none
 * @lock: around the caches (refs-fuse reads from several threads)
 * @tc: table cache pages
 * @ntc: their number
 * @tc_clock: use counter for the LRU
 * @ov: replayed log sectors, sorted by offset
 * @nov: their number
 * @csize: cluster size of compressed clusters (0: none)
 * @cbuf: the last decompressed cluster
 * @cbuf_valid: @cbuf holds one
 * @cbuf_voff: its virtual offset
 */
struct img {
	struct refs_dev dev;
	struct refs_dev *file;
	u64 fsize;
	const struct img_ops *ops;
	void *fmt;
	struct refs_dev *parent;
	pthread_mutex_t lock;
	struct img_tc_page *tc;
	u32 ntc;
	u64 tc_clock;
	struct img_ov_sector *ov;
	u32 nov;
	u32 csize;
	u8 *cbuf;
	bool cbuf_valid;
	u64 cbuf_voff;
};

/* The files of a chain, for loop detection */
struct img_id {
	dev_t dev;
	ino_t ino;
};

struct img_ids {
	struct img_id *id;
	u32 n;
};

/* A path of a parent candidate */
struct img_path {
	char p[4096];
};

static inline u64 img_min(u64 a, u64 b)
{
	return a < b ? a : b;
}

static inline u64 img_max(u64 a, u64 b)
{
	return a > b ? a : b;
}

/**
 * struct img_open - the state of one open, shared down a chain
 * @opts: the caller's options
 * @path: this image's path (NULL for a device without one: no parents)
 * @depth: 0 for the outermost image
 * @ids: the files of the chain so far (shared by the whole chain)
 * @raw: open this file as raw (a backing file whose format says so)
 * @info: this image's info
 */
struct img_open {
	const struct refs_img_opts *opts;
	const char *path;
	u32 depth;
	struct img_ids *ids;
	bool raw;
	struct refs_img_info *info;
};

/* Big-endian loads (VHD, qcow2) */
static inline u16 img_be16(const u8 *p)
{
	return (u16)(p[0] << 8 | p[1]);
}

static inline u32 img_be32(const u8 *p)
{
	return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
}

static inline u64 img_be64(const u8 *p)
{
	return (u64)img_be32(p) << 32 | img_be32(p + 4);
}

__printf(3, 4)
int img_fail(struct img_open *o, int err, const char *fmt, ...);
int img_create(struct refs_dev *file, struct img_open *o,
	       const struct img_ops *ops, void *fmt, u64 vsize,
	       struct img **out);
void img_destroy(struct img *im);
int img_fread(struct img *im, u64 off, void *buf, size_t len);
int img_tc_read(struct img *im, u64 off, void *buf, size_t len);
int img_tc_init(struct img *im, u64 budget);
int img_ov_add(struct img *im, u64 off, const u8 *data);
int img_ov_finish(struct img *im);
int img_open_parent(struct img_open *o, const char *const *cands, u32 ncand,
		    bool raw, struct refs_dev **out,
		    struct refs_img_info *pinfo);
bool img_parent_given(const struct img_open *o);
int img_parent_paths(const struct img_open *o, const char *stored,
		     bool windows, struct img_path *out, u32 max);
void img_guid_text(const u8 *g, char *out);
int img_utf16(const u8 *s, u32 units, bool be, char *out, size_t outlen);
void img_info_chain(struct refs_img_info *info,
		    const struct refs_img_info *pinfo);

int refs_vhdx_open(struct refs_dev *file, struct img_open *o,
		   struct refs_dev **out);
int refs_vhd_open(struct refs_dev *file, struct img_open *o,
		  struct refs_dev **out);
int refs_qcow2_open(struct refs_dev *file, struct img_open *o,
		    struct refs_dev **out);

#endif /* REFS_IMG_INT_H */
