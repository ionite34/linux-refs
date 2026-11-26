// SPDX-License-Identifier: GPL-2.0-only
/*
 * fuzz_recover.c - libFuzzer harness for the deleted-file search (release
 * 1.5 F2, spec 025): refs_rr_open() scans every cluster of a volume for
 * pages, so every byte of the volume is untrusted input to it. Input: one
 * byte selecting a synthetic 3.x namespace volume (builder layouts), then
 * patches as in fuzz_open (4 bytes offset, 1 byte length, the bytes),
 * through the overlay device. The volume is opened, searched, and every
 * file found (at most 64) gets its path and is read.
 */
#include "fuzz_common.h"
#include "refs_ns.h"
#include "refs_recover.h"
#include "tests/refs_overlay.h"

static struct refs_dev *base[RB_NLAYOUTS];

static int borrow_read(struct refs_dev *dev, u64 off, void *buf, size_t len)
{
	return refs_dev_read(dev->priv, off, buf, len);
}

static const struct refs_dev_ops borrow_ops = { .read = borrow_read };

static int count_fn(void *ctx, u64 off, const void *buf, u32 len)
{
	struct refs_rr_result *r = ctx;

	FUZZ_ASSERT(buf && len);
	FUZZ_ASSERT(off + len <= r->size || !r->size);
	return 0;
}

static void search(struct refs_volume *vol)
{
	static char path[4096];
	struct refs_rr_result r;
	struct refs_ns *ns;
	struct refs_rr *rr;
	u32 i;

	if (refs_ns_open(vol, &ns))
		return;
	if (!refs_rr_open(vol, ns, &rr)) {
		for (i = 0; i < refs_rr_count(rr) && i < 64; i++) {
			const struct refs_rr_file *f = refs_rr_get(rr, i);

			if (!refs_rr_path(rr, f, path, sizeof(path)))
				FUZZ_ASSERT(path[0] != '/' &&
					    !strstr(path, "/../"));
			memset(&r, 0, sizeof(r));
			r.size = f->rec.size;
			refs_rr_read(rr, f, count_fn, &r, &r);
			FUZZ_ASSERT(r.good + r.reused + r.failed <= r.size ||
				    r.status == REFS_RR_UNREADABLE);
		}
		refs_rr_close(rr);
	}
	refs_ns_close(ns);
}

int LLVMFuzzerTestOneInput(const u8 *data, size_t size)
{
	struct refs_dev borrowed = { &borrow_ops, NULL, 0 }, *ov = NULL;
	struct refs_volume *vol;
	unsigned int sel, i;

	if (size < 1)
		return 0;
	refs_user_set_log_quiet(true);
	sel = data[0] % RB_NLAYOUTS;
	if (!base[sel]) {
		struct refs_bparams bp = rb_layouts[sel];
		struct rb_vol_opts o = { .nobj = 3, .per_leaf = 8, .ns = true,
					 .ns_dirs = true };

		if (bp.cluster_size == 4096)
			bp.clusters = RB_BIG_CLUSTERS;
		FUZZ_ASSERT(!rb_volume_ex_dev(&bp, &o, &base[sel]));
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
		search(vol);
		refs_volume_close(vol);
	}
	refs_dev_put(ov);
	return 0;
}
