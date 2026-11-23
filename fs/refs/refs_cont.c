// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_cont.c - container table and LCN translation (spec 003 FR-060,
 * FR-061). The table is loaded once into a sorted array; translation is a
 * binary search in it.
 */
#include "refs_btree.h"
#include "refs_cont.h"
#include "refs_le.h"
#include "refs_util.h"

static int cont_bad(const char *what)
{
	refs_err_ratelimited("container table: %s", what);
	return -REFS_EFSCORRUPTED;
}

/**
 * refs_cmap_init() - prepare an empty container map
 * @m: the map
 * @v: geometry
 *
 * The room is bounded by the volume size: a volume of C clusters holds at
 * most C / n + 1 plain containers, n = clusters per container, and every
 * compacted container was one of them before its data moved into the
 * compaction reserves (F-FEAT-032, F-FEAT-050: compaction adds rows, so
 * a compressed volume can have more rows than C / n + 1); twice that
 * bounds the table.
 *
 * Return: 0 or -ENOMEM.
 */
int refs_cmap_init(struct refs_cmap *m, const struct refs_vbr *v)
{
	u64 max = 2 * (v->clusters / v->clusters_per_container + 1);

	memset(m, 0, sizeof(*m));
	if (max > U32_MAX / sizeof(*m->e))
		return -REFS_EFSCORRUPTED;
	m->n = v->clusters_per_container;
	m->vol_clusters = v->clusters;
	m->max = max;
	m->e = refs_zalloc(m->max * sizeof(*m->e));
	return m->e ? 0 : -ENOMEM;
}

/**
 * refs_cmap_free() - free a container map
 * @m: the map
 */
void refs_cmap_free(struct refs_cmap *m)
{
	refs_free(m->e);
	m->e = NULL;
	m->count = 0;
}

/**
 * refs_cmap_add_row() - parse a container table row and add it
 * @m: the map
 * @row: a leaf row of the container table, in key order
 *
 * Key: container ID and the fixed second half (F-CONT-002). Value: the
 * same ID (F-CONT-003), range count exactly 1 (F-CONT-008; other counts
 * refused, FR-061), the range as the last 16 bytes (F-CONT-009,
 * F-CONT-010), inside the volume and not longer than a container
 * (F-CONT-006). IDs must be strictly ascending.
 *
 * Return: 0, -EOPNOTSUPP or -REFS_EFSCORRUPTED.
 */
int refs_cmap_add_row(struct refs_cmap *m, const struct refs_row *row)
{
	const u8 *val = row->val;
	struct refs_cont c;
	u64 end;
	u32 count;

	if (row->key_len != REFS_CONT_KEY_LEN ||
	    memcmp(row->key + REFS_CONT_KEY_TAIL_OFF, REFS_CONT_KEY_TAIL, 8))
		return cont_bad("row key");
	c.id = refs_le64(row->key + REFS_CONT_KEY_ID_OFF);
	if (row->val_len < REFS_CONT_FIXED_SIZE + REFS_CONT_RANGE_SIZE)
		return cont_bad("row value too short");
	if (refs_le64(val + REFS_CONT_ID_OFF) != c.id)
		return cont_bad("key and value IDs differ");
	if (c.id < 2)		/* there are no containers 0 and 1 (F-CONT-002) */
		return cont_bad("container ID below 2");
	count = refs_le32(val + REFS_CONT_RANGE_COUNT_OFF);
	c.flags = refs_le32(val + REFS_CONT_FLAGS_OFF);
	/*
	 * A compacted container (flag 0x8) has 1 to 4 ranges of virtual LCNs
	 * in other containers (F-CONT-013; two seen on EXP-097). 1.0 never
	 * translates through it (refs_vlcn_to_lcn() refuses it by its flags,
	 * per file), so its ranges are only checked for their count and room.
	 */
	if (c.flags & REFS_CONT_FLAG_COMPACTED) {
		if (!count || count > 4 ||
		    row->val_len < REFS_CONT_FIXED_SIZE +
				   count * REFS_CONT_RANGE_SIZE)
			return cont_bad("compacted range count");
		c.start = 0;
		c.len = 0;
		goto add;
	}
	if (count != 1) {
		refs_err_ratelimited("container %llu has %u ranges; only 1 is supported",
				     (unsigned long long)c.id, count);
		return -EOPNOTSUPP;
	}
	c.start = refs_le64(val + row->val_len - REFS_CONT_RANGE_SIZE);
	c.len = refs_le64(val + row->val_len - REFS_CONT_RANGE_SIZE + 8);
	if (!c.len || c.len > m->n || check_add_overflow(c.start, c.len, &end) ||
	    end > m->vol_clusters)
		return cont_bad("range outside the volume");
add:
	if (m->count && c.id <= m->e[m->count - 1].id)
		return cont_bad("IDs not ascending");
	if (m->count == m->max)
		return cont_bad("more containers than the volume can hold");
	m->e[m->count++] = c;
	return 0;
}

static int cmap_row(void *ctx, const struct refs_row *row)
{
	if (row->flags)
		return cont_bad("row flags");
	return refs_cmap_add_row(ctx, row);
}

/**
 * refs_cmap_load() - load the container table
 * @m: an empty map from refs_cmap_init()
 * @pc: device, geometry and volume signature
 * @root: root reference of the container table (real LCNs, F-CKPT-036)
 * @table_id: its table ID (0x0B or 0x0C)
 *
 * Walks the whole table with the bounded cursor (container IDs in key
 * order, F-BTREE-059) and checks its schema (F-CKPT-036).
 *
 * Return: 0 or a negative errno; @m is left empty on error.
 */
int refs_cmap_load(struct refs_cmap *m, const struct refs_pctx *pc,
		   const struct refs_pageref *root, u64 table_id)
{
	struct refs_tree t = { .pc = pc, .root = root, .table_id = table_id,
			       .cmp = refs_cmp_u64_pair };
	struct refs_tree_info info;
	int ret;

	m->count = 0;
	ret = refs_tree_iter(&t, cmap_row, m, &info);
	if (!ret && info.schema != REFS_SCHEMA_CONTAINER)
		ret = cont_bad("schema");
	if (ret)
		m->count = 0;
	return ret;
}

/**
 * refs_cmap_load_pair() - load the container table, first or second copy
 * @m: an empty map from refs_cmap_init()
 * @pc: device, geometry and volume signature
 * @ck: the chosen checkpoint
 * @copy: set to 0 (root 7) or 1 (root 8, F-CKPT-043) for the copy used
 *
 * The second copy is used as a whole when the first fails (plan "Second
 * copies"); a warning is logged.
 *
 * Return: 0, or the first copy's error when both fail.
 */
int refs_cmap_load_pair(struct refs_cmap *m, const struct refs_pctx *pc,
			const struct refs_ckpt *ck, int *copy)
{
	int ret, ret2;

	ret = refs_cmap_load(m, pc, &ck->roots[REFS_ROOT_CONTAINER],
			     REFS_TID_CONTAINER);
	if (!ret) {
		*copy = 0;
		return 0;
	}
	refs_warn("container table (root 7) unreadable (%d), using root 8", ret);
	ret2 = refs_cmap_load(m, pc, &ck->roots[REFS_ROOT_CONTAINER2],
			      REFS_TID_CONTAINER2);
	if (ret2) {
		refs_err("both container tables are unreadable (%d, %d)", ret,
			 ret2);
		return ret;
	}
	*copy = 1;
	return 0;
}

/**
 * refs_vlcn_to_lcn() - translate a virtual LCN
 * @m: the container map
 * @vlcn: virtual LCN
 * @lcn: the real LCN
 *
 * Container ID = vlcn / (2n), offset = vlcn mod (2n); the offset must lie
 * inside the container's range (F-CONT-011). Containers marked compressed
 * or compacted are refused (F-FEAT-027, spec 005 FR-060).
 *
 * Return: 0, -REFS_EFSCORRUPTED (no such container, offset beyond the
 * range) or -EOPNOTSUPP (compressed or compacted container).
 */
int refs_vlcn_to_lcn(const struct refs_cmap *m, u64 vlcn, u64 *lcn)
{
	u64 id = vlcn / (2 * m->n), off = vlcn % (2 * m->n);
	u32 lo = 0, hi = m->count;

	while (lo < hi) {
		u32 mid = lo + (hi - lo) / 2;

		if (m->e[mid].id < id) {
			lo = mid + 1;
		} else if (m->e[mid].id > id) {
			hi = mid;
		} else {
			/*
			 * compressed or compacted (F-FEAT-027, F-FEAT-032): the
			 * clusters do not hold the data as stored (F-FEAT-022),
			 * and the offset may lie past the compacted range: the
			 * flags decide first, so it is "not supported", never
			 * "damaged"
			 */
			if (m->e[mid].flags & (REFS_CONT_FLAG_COMPRESSED |
					       REFS_CONT_FLAG_COMPACTED)) {
				refs_err_ratelimited("container %llu is compressed or compacted (flags 0x%x); not supported",
						     (unsigned long long)id,
						     m->e[mid].flags);
				return -EOPNOTSUPP;
			}
			if (off >= m->e[mid].len)
				break;
			*lcn = m->e[mid].start + off;
			return 0;
		}
	}
	refs_err_ratelimited("virtual LCN %llu cannot be translated",
			     (unsigned long long)vlcn);
	return -REFS_EFSCORRUPTED;
}
