// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_open.c - libFuzzer harness for the whole open-and-walk path (spec
 * 003 T022, spec 004 T014). Input: one byte selecting a synthetic volume
 * (builder layout; the next eight values select namespace volumes, which
 * are also listed recursively and searched by name, and the last two the
 * ReFS 1.1 and 1.2 builder volumes of spec 016, walked the same way),
 * then patches: 4 bytes offset (taken modulo the volume size), 1 byte
 * length, that many bytes. The patches go through the overlay device over
 * an unchanged copy of the volume; then the volume is opened, every global
 * table and every object's tree walked, and every object looked up.
 */
#include "fuzz_common.h"
#include "refs_ns.h"
#include "refs_ea.h"
#include "refs_stream.h"
#include "refs_upcase.h"
#include "refs_obj.h"
#include "tests/refs_overlay.h"

/* the plain layouts, the namespace volumes, then ReFS 1.1 and 1.2 */
#define NBASES	(2 * RB_NLAYOUTS + 2)
static struct refs_dev *base[NBASES];

/* A device that reads from a base device and does not own it */
static int borrow_read(struct refs_dev *dev, u64 off, void *buf, size_t len)
{
	return refs_dev_read(dev->priv, off, buf, len);
}

static const struct refs_dev_ops borrow_ops = { .read = borrow_read };

struct walkctx {
	struct refs_volume *vol;
	u64 n;
};

static int each_object(void *ctx, const struct refs_object *o)
{
	struct walkctx *w = ctx;
	struct refs_tree t = { .pc = &w->vol->pc, .cmap = &w->vol->cmap,
			       .root = &o->root, .table_id = o->id };
	struct refs_object l;

	refs_tree_iter(&t, fuzz_touch_row, NULL, NULL);
	if (!refs_obj_lookup(w->vol, o->id, &l))
		FUZZ_ASSERT(l.id == o->id);
	return ++w->n > 4096 ? REFS_ITER_STOP : 0;
}

/* Namespace: bounded recursive listing, lookups of every name */
struct nswalk {
	struct refs_ns *ns;
	u64 cur;		/* the directory being listed */
	u64 dirs[64];
	u32 ndirs;
	u32 entries;
	u8 names[16][2 * REFS_NS_NAME_MAX];
	u16 lens[16];
	u64 in[16];
	u32 nnames;
};

static int ns_entry(void *ctx, const struct refs_entry *e)
{
	struct refs_row nr = { e->name, 2 * e->name_len, e->name, 0, 0 };
	struct nswalk *w = ctx;
	u32 i;

	fuzz_touch_row(NULL, &nr);
	if (e->is_dir && w->ndirs < 64) {
		for (i = 0; i < w->ndirs && w->dirs[i] != e->dir_id; i++)
			;
		if (i == w->ndirs)
			w->dirs[w->ndirs++] = e->dir_id;
	}
	if (w->nnames < 16 && e->name_len <= REFS_NS_NAME_MAX) {
		memcpy(w->names[w->nnames], e->name, 2 * e->name_len);
		w->lens[w->nnames] = e->name_len;
		w->in[w->nnames++] = w->cur;
	}
	return ++w->entries > 4096 ? REFS_ITER_STOP : 0;
}

static int fuzz_ent(void *ctx, const struct refs_stream_ent *se)
{
	FUZZ_ASSERT(se->name && se->name_len);
	return 0;
}

/*
 * Open an entry's unnamed data, read a little, list its streams, read its
 * extended attributes
 */
static void fuzz_streams(struct refs_ns *ns, const struct refs_entry *e)
{
	struct refs_ea_set set;
	struct refs_stream *s;
	u8 buf[512];
	u32 done;

	if (!refs_stream_open(ns, e, REFS_S_DATA, NULL, 0, &s)) {
		if (!refs_stream_read(s, 0, buf, sizeof(buf), &done))
			FUZZ_ASSERT(done <= sizeof(buf));
		refs_stream_close(s);
	}
	refs_stream_list(ns, e, fuzz_ent, NULL);
	if (!refs_ea_read(ns, e, &set))
		refs_ea_free(&set);
}

static void walk_namespace(struct refs_volume *vol)
{
	static struct nswalk w;
	struct refs_entry e;
	u32 d, i;

	memset(&w, 0, sizeof(w));
	if (refs_ns_open(vol, &w.ns))
		return;
	w.dirs[w.ndirs++] = REFS_NS_ROOT;
	for (d = 0; d < w.ndirs; d++) {
		w.cur = w.dirs[d];
		refs_ns_list(w.ns, w.cur, REFS_NS_INFO, ns_entry, &w);
	}
	for (i = 0; i < w.nnames; i++) {
		static u8 nb[2 * REFS_NS_NAME_MAX], var[2 * REFS_NS_NAME_MAX];
		u16 len = w.lens[i], k;

		/* a lookup never returns a name that was not asked for */
		if (!refs_ns_lookup(w.ns, w.in[i], w.names[i], len, &e, nb))
			FUZZ_ASSERT(e.name_len == len &&
				    refs_name_eq_exact(e.name, len, w.names[i],
						       len));
		/* ASCII letters in the other case: search and scan */
		for (k = 0; k < len; k++) {
			u16 c = refs_le16(w.names[i] + 2 * k);

			if ((c | 0x20) >= 'a' && (c | 0x20) <= 'z')
				c ^= 0x20;
			var[2 * k] = c;
			var[2 * k + 1] = c >> 8;
		}
		if (!refs_ns_lookup(w.ns, w.in[i], var, len, &e, nb))
			FUZZ_ASSERT(e.name_len == len &&
				    refs_name_eq_nocase(w.ns->upcase, e.name, len,
							var, len));
		if (!refs_ns_lookup_scan(w.ns, w.in[i], var, len, &e, nb))
			FUZZ_ASSERT(e.name_len == len &&
				    refs_name_eq_nocase(w.ns->upcase, e.name, len,
							var, len));
		/* the entry's data and streams (spec 005) */
		if (!refs_ns_lookup(w.ns, w.in[i], w.names[i], len, &e, nb))
			fuzz_streams(w.ns, &e);
		/* the same name as a path from the root */
		refs_ns_resolve(w.ns, w.names[i], w.lens[i], &e, NULL);
	}
	refs_ns_close(w.ns);
}

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	struct refs_dev borrowed = { &borrow_ops, NULL, 0 }, *ov = NULL;
	struct walkctx w = {};
	struct refs_volume *vol;
	unsigned int sel, i;

	if (size < 1)
		return 0;
	refs_user_set_log_quiet(true);
	sel = data[0] % NBASES;
	if (!base[sel] && sel >= 2 * RB_NLAYOUTS) {	/* spec 016 T009 */
		u64 bytes;
		u8 *img = rb_v1x_volume(sel - 2 * RB_NLAYOUTS + 1, RB_V1X_OK,
					&bytes);

		FUZZ_ASSERT(img);
		FUZZ_ASSERT(!refs_memdev_create(img, bytes, &base[sel]));
		refs_free(img);
	}
	if (!base[sel]) {
		struct refs_bparams bp = rb_layouts[sel % RB_NLAYOUTS];
		struct rb_vol_opts o = { .nobj = 3, .per_leaf = 8, .ns = true,
					 .ns_dirs = true };

		if (sel < RB_NLAYOUTS) {
			FUZZ_ASSERT(!rb_volume_dev(&bp, &base[sel]));
		} else {
			if (bp.cluster_size == 4096)
				bp.clusters = RB_BIG_CLUSTERS;
			FUZZ_ASSERT(!rb_volume_ex_dev(&bp, &o, &base[sel]));
		}
	}
	borrowed.priv = base[sel];
	borrowed.size = base[sel]->size;
	if (refs_overlay_create(&borrowed, &ov))
		return 0;
	for (i = 1; i + 5 <= size;) {
		u32 len = data[i + 4];
		u64 off = refs_le32(data + i) % ov->size;

		i += 5;
		if (len > size - i)
			len = size - i;
		if (len && off + len <= ov->size)
			refs_overlay_patch(ov, off, data + i, len);
		i += len;
	}

	if (!refs_volume_open(ov, NULL, &vol)) {
		for (i = 0; i < vol->ck.nroots; i++) {
			const struct refs_global_root *g = &vol->ck.groots[i];
			struct refs_tree t = {
				.pc = &vol->pc, .cmap = g->real ? NULL : &vol->cmap,
				.root = &vol->ck.roots[i], .table_id = g->table_id };

			refs_tree_iter(&t, fuzz_touch_row, NULL, NULL);
		}
		w.vol = vol;
		refs_obj_iter(vol, each_object, &w);
		if (sel >= RB_NLAYOUTS)
			walk_namespace(vol);
		refs_volume_close(vol);
	}
	refs_dev_put(ov);
	return 0;
}
