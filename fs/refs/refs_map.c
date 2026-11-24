// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_map.c - the Linux mapping of Windows metadata (spec 009 T001):
 * which named streams Linux shows and under which names, the names of
 * their xattrs, and the values of the Windows attribute xattrs. Plain code
 * on the shim, for refs-fuse and the kernel driver alike.
 */
#include "refs_map.h"
#include "refs_name.h"
#include "refs_shim.h"

/* Room for a display name: up to six bytes per code unit (\uXXXX) */
#define DISP_MAX	(6 * REFS_NS_NAME_MAX + 8)

/**
 * refs_map_name_ok() - can a display name be a Linux name
 * @name: the name
 * @len: its length in bytes
 *
 * Return: true unless it is empty, longer than 255 bytes, ".", ".." or
 * holds '/' or NUL (spec 009 FR-004).
 */
bool refs_map_name_ok(const char *name, size_t len)
{
	size_t i;

	if (!len || len > REFS_MAP_NAME_MAX)
		return false;
	if ((len == 1 && name[0] == '.') ||
	    (len == 2 && name[0] == '.' && name[1] == '.'))
		return false;
	for (i = 0; i < len; i++)
		if (name[i] == '/' || !name[i])
			return false;
	return true;
}

/* What a listing passes on: named streams, snapshots or both */
enum map_what { MAP_STREAMS, MAP_SNAPSHOTS, MAP_BOTH };

struct map_ctx {
	refs_map_fn fn;
	void *ctx;
	char *disp;
	enum map_what what;
};

static int map_one(void *ctx, const struct refs_stream_ent *se)
{
	struct map_ctx *mc = ctx;
	struct refs_map_stream ms = { .name = mc->disp, .se = se };
	size_t len;

	if ((se->snapshot && mc->what == MAP_STREAMS) ||
	    (!se->snapshot && mc->what == MAP_SNAPSHOTS))
		return 0;
	len = refs_utf16_to_display(se->name, se->name_len, mc->disp,
				    DISP_MAX);
	if (len >= DISP_MAX || !refs_map_name_ok(mc->disp, len)) {
		refs_err_ratelimited("a %s name that cannot be a Linux name is not shown",
				     se->snapshot ? "snapshot" : "stream");
		return 0;
	}
	ms.len = len;
	return mc->fn(mc->ctx, &ms);
}

static int map_rec(struct refs_volume *vol, const struct refs_recval *rv,
		   enum map_what what, refs_map_fn fn, void *ctx)
{
	struct map_ctx mc = { fn, ctx, refs_zalloc(DISP_MAX), what };
	int ret;

	if (!mc.disp)
		return -ENOMEM;
	ret = refs_stream_list_rec(vol, rv, map_one, &mc);
	refs_free(mc.disp);
	return ret;
}

static int map_ent(struct refs_ns *ns, const struct refs_entry *e,
		   enum map_what what, refs_map_fn fn, void *ctx)
{
	struct map_ctx mc = { fn, ctx, refs_zalloc(DISP_MAX), what };
	int ret;

	if (!mc.disp)
		return -ENOMEM;
	ret = refs_stream_list(ns, e, map_one, &mc);
	refs_free(mc.disp);
	return ret;
}

/**
 * refs_map_streams_rec() - the named streams Linux shows, of a record
 * @vol: the volume
 * @rv: the record
 * @fn: called for each, in the order of the stream layer; a nonzero
 *	return stops the listing (REFS_ITER_STOP: no error)
 * @ctx: passed to @fn
 *
 * Snapshots are left out; names that cannot be Linux names are skipped
 * with a log line (spec 009 FR-004).
 *
 * Return: 0, @fn's negative return, or the stream layer's error.
 */
int refs_map_streams_rec(struct refs_volume *vol, const struct refs_recval *rv,
			 refs_map_fn fn, void *ctx)
{
	return map_rec(vol, rv, MAP_STREAMS, fn, ctx);
}

/**
 * refs_map_streams() - the named streams Linux shows, of an entry
 * @ns: the namespace
 * @e: the entry
 * @fn: as for refs_map_streams_rec()
 * @ctx: passed to @fn
 *
 * Return: as refs_map_streams_rec().
 */
int refs_map_streams(struct refs_ns *ns, const struct refs_entry *e,
		     refs_map_fn fn, void *ctx)
{
	return map_ent(ns, e, MAP_STREAMS, fn, ctx);
}

/**
 * refs_map_snapshots_rec() - the stream snapshots Linux shows, of a record
 *	(spec 014 T001): the files of the stream folder's ":snapshots"
 * @vol: the volume
 * @rv: the record
 * @fn: as for refs_map_streams_rec(); @ms->se->snapshot is set
 * @ctx: passed to @fn
 *
 * Names that cannot be Linux names are skipped with a log line, as for
 * streams. Whether a snapshot reads is decided when it is opened.
 *
 * Return: as refs_map_streams_rec().
 */
int refs_map_snapshots_rec(struct refs_volume *vol,
			   const struct refs_recval *rv, refs_map_fn fn,
			   void *ctx)
{
	return map_rec(vol, rv, MAP_SNAPSHOTS, fn, ctx);
}

/**
 * refs_map_snapshots() - the stream snapshots Linux shows, of an entry
 * @ns: the namespace
 * @e: the entry
 * @fn: as for refs_map_snapshots_rec()
 * @ctx: passed to @fn
 *
 * Return: as refs_map_streams_rec().
 */
int refs_map_snapshots(struct refs_ns *ns, const struct refs_entry *e,
		       refs_map_fn fn, void *ctx)
{
	return map_ent(ns, e, MAP_SNAPSHOTS, fn, ctx);
}

static int found_one(void *ctx, const struct refs_map_stream *ms)
{
	*(bool *)ctx = true;
	return REFS_ITER_STOP;
}

/**
 * refs_map_has_streams() - does an entry have a stream or a snapshot
 *	Linux shows (it then has a stream list, spec 014)
 * @ns: the namespace
 * @e: the entry
 * @has: the answer
 *
 * Return: 0 or the stream layer's error.
 */
int refs_map_has_streams(struct refs_ns *ns, const struct refs_entry *e,
			 bool *has)
{
	int ret;

	*has = false;
	ret = map_ent(ns, e, MAP_BOTH, found_one, has);
	return ret == REFS_ITER_STOP ? 0 : ret;
}

/**
 * refs_map_xattr_name() - the xattr name of a stream: "user." + its name
 * @name: the stream's display name
 * @len: its length in bytes
 * @out: the xattr name, NUL-terminated
 * @size: room in @out
 *
 * Return: the length, or -ENAMETOOLONG beyond 255 bytes or @size.
 */
int refs_map_xattr_name(const char *name, size_t len, char *out, size_t size)
{
	size_t p = sizeof(REFS_MAP_XATTR_PREFIX) - 1;

	if (p + len > REFS_MAP_NAME_MAX || p + len + 1 > size)
		return -ENAMETOOLONG;
	memcpy(out, REFS_MAP_XATTR_PREFIX, p);
	memcpy(out + p, name, len);
	out[p + len] = 0;
	return p + len;
}

/**
 * refs_map_attrib_of() - which attribute xattr a name is
 * @xname: the full xattr name
 *
 * Return: an enum refs_map_attrib value, or -ENODATA.
 */
int refs_map_attrib_of(const char *xname)
{
	if (!strcmp(xname, "system.dos_attrib"))
		return REFS_MAP_DOS;
	if (!strcmp(xname, "system.ntfs_attrib"))
		return REFS_MAP_NTFS;
	if (!strcmp(xname, "system.ntfs_attrib_be"))
		return REFS_MAP_NTFS_BE;
	return -ENODATA;
}

/**
 * refs_map_attrib() - the value of an attribute xattr
 * @attributes: the attributes as Windows reports them (F-NS-022)
 * @which: the xattr
 * @out: the value, room for 4 bytes
 *
 * Return: its length (1 or 4).
 */
u32 refs_map_attrib(u32 attributes, enum refs_map_attrib which, u8 *out)
{
	switch (which) {
	case REFS_MAP_DOS:
		out[0] = attributes & 0xFF;
		return 1;
	case REFS_MAP_NTFS:
		memcpy(out, &attributes, 4);	/* CPU order, as ntfs3 */
		return 4;
	default:
		out[0] = attributes >> 24;
		out[1] = attributes >> 16;
		out[2] = attributes >> 8;
		out[3] = attributes;
		return 4;
	}
}
