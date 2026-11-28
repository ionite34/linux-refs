// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_upcase.c - the upcase table (objects 0x7 and 0x8, F-NS-023) and name
 * equality (F-NS-007). Names are UTF-16LE byte strings whose lengths are
 * given in code units; they are compared as stored, never converted.
 */
#include "refs_le.h"
#include "refs_obj.h"
#include "refs_stream.h"
#include "refs_upcase.h"
#include "refs_util.h"

#define UPCASE_OBJ	0x7	/* F-NS-023, F-OBJ-013 */
#define UPCASE_OBJ2	0x8
#define UPCASE_TEXT	"Upcase Table"
#define UPCASE_TEXT_LEN	12
#define UPCASE_BYTES	(2 * REFS_UPCASE_ENTRIES)
#define V1X_VOLTAB	0x500	/* F-V1X-042: the volume table */
#define V1X_UPCASE_ROW	0x530	/* F-V1X-042: its upcase row (u64 key) */

struct upcase_ctx {
	u8 *buf;	/* the table bytes as they arrive */
	u32 index;	/* key the next row must have */
	u32 bytes;	/* table bytes so far */
	u32 piece;	/* size of the first piece; all but the last share it */
	bool short_piece;	/* a shorter (last) piece was seen */
};

static int upcase_bad(const char *what)
{
	refs_err("upcase table: %s", what);
	return -REFS_EFSCORRUPTED;
}

/*
 * Rows in key order (F-NS-029): 0 the text (F-NS-030), 1 the count
 * (F-NS-031), 2... pieces of the table (F-NS-032): their size depends on
 * the cluster size, so it is taken from the first piece; every piece but
 * the last has that size, the last is not longer.
 */
static int upcase_row(void *ctx, const struct refs_row *row)
{
	struct upcase_ctx *u = ctx;

	if (row->key_len != 4 || refs_le32(row->key) != u->index)
		return upcase_bad("row keys are not 0, 1, 2, ...");
	if (u->index == 0) {
		if (row->val_len != UPCASE_TEXT_LEN ||
		    memcmp(row->val, UPCASE_TEXT, UPCASE_TEXT_LEN))
			return upcase_bad("no \"Upcase Table\" text");
	} else if (u->index == 1) {
		if (row->val_len != 4 || refs_le32(row->val) != REFS_UPCASE_ENTRIES)
			return upcase_bad("entry count");
	} else {
		if (u->index == 2)
			u->piece = row->val_len;
		if (u->short_piece || !row->val_len || row->val_len > u->piece ||
		    !refs_in_bounds(UPCASE_BYTES, u->bytes, row->val_len))
			return upcase_bad("piece sizes");
		if (row->val_len < u->piece)
			u->short_piece = true;
		memcpy(u->buf + u->bytes, row->val, row->val_len);
		u->bytes += row->val_len;
	}
	u->index++;
	return 0;
}

/*
 * The contents of a table (F-NS-040; review finding 19): Windows' two
 * tables (3.x, 1.x) map ASCII to itself except a to z, the surrogates to
 * themselves, are idempotent, and fold at most two units together. A table
 * that does not would make distinct names equal (and '.', '/' or NUL equal
 * to a letter), so it is refused like a damaged one. No rule on which
 * units change: 3.x maps uppercase letters to lowercase too (F-NS-040).
 */
static int check_map(const u16 *map)
{
	u8 *count;
	u32 c;
	int ret = 0;

	for (c = 0; c < 0x80; c++)
		if (map[c] != (c >= 'a' && c <= 'z' ? c - 0x20 : c))
			return upcase_bad("ASCII not mapped as Windows maps it");
	for (c = 0xD800; c <= 0xDFFF; c++)
		if (map[c] != c)
			return upcase_bad("a surrogate is mapped");
	/*
	 * Nothing from 0x80 up onto ASCII (review N3: U+2024 onto '.' would
	 * otherwise pass, two units being allowed per value); F-NS-040: every
	 * change is a cased letter onto its case partner, never ASCII
	 */
	for (c = 0x80; c < REFS_UPCASE_ENTRIES; c++)
		if (map[c] < 0x80)
			return upcase_bad("a unit from 0x80 up maps onto ASCII");
	count = refs_zalloc(REFS_UPCASE_ENTRIES);
	if (!count)
		return -ENOMEM;
	for (c = 0; c < REFS_UPCASE_ENTRIES && !ret; c++) {
		if (map[map[c]] != map[c])
			ret = upcase_bad("not idempotent");
		else if (++count[map[c]] > 2)
			ret = upcase_bad("more than two units fold together");
	}
	refs_free(count);
	return ret;
}

static int load_copy(struct refs_volume *vol, u64 id, u16 *map)
{
	struct upcase_ctx u = {};
	struct refs_object o;
	struct refs_tree t = {};
	u32 i;
	int ret;

	ret = refs_obj_lookup(vol, id, &o);
	if (ret)
		return ret;
	u.buf = refs_zalloc(UPCASE_BYTES);
	if (!u.buf)
		return -ENOMEM;
	t.pc = &vol->pc;
	t.cmap = &vol->cmap;
	t.root = &o.root;
	t.table_id = id;
	t.cmp = NULL;	/* order checked by the key sequence itself */
	ret = refs_tree_iter(&t, upcase_row, &u, NULL);
	if (!ret && (u.index < 3 || u.bytes != UPCASE_BYTES))
		ret = upcase_bad("table size");
	if (!ret)
		for (i = 0; i < REFS_UPCASE_ENTRIES; i++)
			map[i] = refs_le16(u.buf + 2 * i);
	refs_free(u.buf);
	return ret ? ret : check_map(map);
}

struct v1x_ctx {
	struct refs_volume *vol;
	u8 *buf;
	int ret;
	bool found;
};

/* Row 0x530 of the volume table: an embedded stream table (F-V1X-042) */
static int v1x_row(void *ctx, const struct refs_row *row)
{
	struct v1x_ctx *u = ctx;

	if (row->key_len != 8 || refs_le64(row->key) != V1X_UPCASE_ROW)
		return 0;
	u->found = true;
	u->ret = refs_stream_read_v1x_table(u->vol, V1X_VOLTAB, row->val,
					    row->val_len, u->buf, UPCASE_BYTES);
	return REFS_ITER_STOP;
}

/*
 * ReFS 1.x (spec 016 T005, F-V1X-042): the table is the first 0x20000
 * bytes of the stream in row 0x530 of the volume table (object 0x500),
 * the 65,536 entries directly; it differs from the 3.x table and decides
 * the order of the volume's directories, so it is never replaced by it
 */
static int load_v1x(struct refs_volume *vol, u16 *map)
{
	struct v1x_ctx u = { .vol = vol };
	struct refs_object o;
	struct refs_tree t = {};
	u32 i;
	int ret;

	ret = refs_obj_lookup(vol, V1X_VOLTAB, &o);
	if (ret)
		return ret;
	u.buf = refs_zalloc(UPCASE_BYTES);
	if (!u.buf)
		return -ENOMEM;
	t.pc = &vol->pc;
	t.root = &o.root;
	t.table_id = V1X_VOLTAB;
	ret = refs_tree_iter(&t, v1x_row, &u, NULL);
	if (!ret && !u.found)
		ret = upcase_bad("no row 0x530 in the volume table");
	if (!ret)
		ret = u.ret;
	if (!ret)
		for (i = 0; i < REFS_UPCASE_ENTRIES; i++)
			map[i] = refs_le16(u.buf + 2 * i);
	refs_free(u.buf);
	return ret ? ret : check_map(map);
}

/**
 * refs_upcase_load() - read the volume's upcase table
 * @vol: the volume
 * @out: the table, REFS_UPCASE_ENTRIES 16-bit values; free with
 *	refs_upcase_free()
 *
 * Reads object 0x7 and, when that fails, object 0x8 as a whole (identical
 * row by row, F-NS-033). Row keys must be 0, 1, 2, ... without gaps
 * (F-NS-029), row 0 exactly "Upcase Table" (F-NS-030), row 1 the u32
 * count 0x10000 (F-NS-031), rows 2 and up pieces of one size, the last
 * not longer, adding up to exactly 131,072 bytes (F-NS-032).
 *
 * Return: 0 or a negative errno.
 */
int refs_upcase_load(struct refs_volume *vol, u16 **out)
{
	u16 *map = refs_zalloc(UPCASE_BYTES);
	int ret;

	if (!map)
		return -ENOMEM;
	if (vol->vbr.v1x) {
		ret = load_v1x(vol, map);
		if (ret) {
			refs_free(map);
			return ret;
		}
		*out = map;
		return 0;
	}
	ret = load_copy(vol, UPCASE_OBJ, map);
	if (ret) {
		refs_warn("upcase table 0x7 unreadable (%d), using 0x8", ret);
		ret = load_copy(vol, UPCASE_OBJ2, map);
	}
	if (ret) {
		refs_free(map);
		return ret;
	}
	*out = map;
	return 0;
}

/**
 * refs_upcase_free() - free a table from refs_upcase_load()
 * @map: the table, or NULL
 */
void refs_upcase_free(u16 *map)
{
	refs_free(map);
}

/**
 * refs_name_eq_exact() - names equal code unit for code unit
 * @a: first name, UTF-16LE
 * @alen: its length in code units
 * @b: second name, UTF-16LE
 * @blen: its length in code units
 *
 * Return: true when equal.
 */
bool refs_name_eq_exact(const u8 *a, u16 alen, const u8 *b, u16 blen)
{
	return alen == blen && !memcmp(a, b, 2 * (size_t)alen);
}

/**
 * refs_name_eq_nocase() - names equal after upcasing every code unit
 * @map: the volume's upcase table
 * @a: first name, UTF-16LE
 * @alen: its length in code units
 * @b: second name, UTF-16LE
 * @blen: its length in code units
 *
 * Every UTF-16 code unit is mapped through the upcase table (F-NS-007);
 * surrogates are mapped as single units, as the table holds one entry per
 * code unit.
 *
 * Return: true when equal.
 */
bool refs_name_eq_nocase(const u16 *map, const u8 *a, u16 alen, const u8 *b,
			 u16 blen)
{
	u16 i;

	if (alen != blen)
		return false;
	for (i = 0; i < alen; i++)
		if (map[refs_le16(a + 2 * i)] != map[refs_le16(b + 2 * i)])
			return false;
	return true;
}
