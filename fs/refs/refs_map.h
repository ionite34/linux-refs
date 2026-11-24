/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_map.h - the Linux mapping of Windows metadata (spec 009): the
 * stream folder layout, the names of stream xattrs and the Windows
 * attribute xattrs, shared by refs-fuse and the kernel driver so that
 * both show the same tree (design goal G6).
 */
#ifndef REFS_MAP_H
#define REFS_MAP_H

#include "refs_stream.h"

#define REFS_MAP_STREAM_DIR	".refs-streams"	/* clarification 1 */
#define REFS_MAP_OWN		":"		/* clarification 2 */
#define REFS_MAP_SNAPDIR	":snapshots"	/* spec 014 clar. 1 */
#define REFS_MAP_NAME_MAX	255		/* a Linux name, in bytes */
#define REFS_MAP_XATTR_MAX	65536		/* largest xattr value */
#define REFS_MAP_XATTR_PREFIX	"user."		/* design goals clar. 2 */
#define REFS_MAP_REPARSE_XATTR	"system.refs_reparse"	/* clar. 3 */

/* Mount option streams= (clarification 4) */
enum refs_map_mode {
	REFS_MAP_FOLDER,	/* the stream folder and the xattrs */
	REFS_MAP_XATTR,		/* the xattrs only */
	REFS_MAP_NONE,		/* neither */
};

/* The Windows attribute xattrs as ntfs3 offers them (clarification 6) */
enum refs_map_attrib {
	REFS_MAP_DOS,		/* system.dos_attrib: u8, the low byte */
	REFS_MAP_NTFS,		/* system.ntfs_attrib: u32, CPU order */
	REFS_MAP_NTFS_BE,	/* system.ntfs_attrib_be: u32, big-endian */
};

/**
 * struct refs_map_stream - one named stream as Linux shows it
 * @name: its display name, NUL-terminated; valid only during the callback
 * @len: its length in bytes
 * @se: the stream as the stream layer lists it
 */
struct refs_map_stream {
	const char *name;
	u16 len;
	const struct refs_stream_ent *se;
};

typedef int (*refs_map_fn)(void *ctx, const struct refs_map_stream *ms);

bool refs_map_name_ok(const char *name, size_t len);
int refs_map_streams_rec(struct refs_volume *vol, const struct refs_recval *rv,
			 refs_map_fn fn, void *ctx);
int refs_map_streams(struct refs_ns *ns, const struct refs_entry *e,
		     refs_map_fn fn, void *ctx);
int refs_map_snapshots_rec(struct refs_volume *vol,
			   const struct refs_recval *rv, refs_map_fn fn,
			   void *ctx);
int refs_map_snapshots(struct refs_ns *ns, const struct refs_entry *e,
		       refs_map_fn fn, void *ctx);
int refs_map_has_streams(struct refs_ns *ns, const struct refs_entry *e,
			 bool *has);
int refs_map_xattr_name(const char *name, size_t len, char *out, size_t size);
int refs_map_attrib_of(const char *xname);
u32 refs_map_attrib(u32 attributes, enum refs_map_attrib which, u8 *out);

#endif /* REFS_MAP_H */
