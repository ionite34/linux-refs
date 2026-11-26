// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_recover_test.c - KUnit-style tests of the deleted-file search
 * (release 1.5 F2, spec 025 T006) on builder namespace volumes. An
 * "outdated" directory page is made by copying the root directory's page
 * to a free place, with its self LCNs set to that place (F-FOR-003) and
 * the table ID of a directory that does not exist: every file row in it
 * is then a deleted file of an unknown folder, whose data clusters a live
 * file uses (so never complete or unverified with data). Userspace only.
 */
#include <stdlib.h>
#include <string.h>

#include <kunit/test.h>

#include "refs_format.h"
#include "refs_le.h"
#include "refs_obj.h"
#include "refs_recover.h"
#include "tests/refs_build.h"

#define GONE_DIR	0x7FF	/* a directory ID no volume of ours has */

struct rr_vol {
	u8 *img;
	u64 bytes;
	const struct refs_bparams *bp;
	struct refs_bparams b;
};

static int open_search(struct kunit *test, struct rr_vol *rv,
		       struct refs_rr **rr, struct refs_volume **vol,
		       struct refs_ns **ns, struct refs_dev **dev)
{
	int ret;

	KUNIT_ASSERT_EQ(test, refs_memdev_create(rv->img, rv->bytes, dev), 0);
	ret = refs_volume_open(*dev, NULL, vol);
	KUNIT_ASSERT_EQ(test, ret, 0);
	KUNIT_ASSERT_EQ(test, refs_ns_open(*vol, ns), 0);
	return refs_rr_open(*vol, *ns, rr);
}

static void close_all(struct refs_rr *rr, struct refs_volume *vol,
		      struct refs_ns *ns, struct refs_dev *dev)
{
	refs_rr_close(rr);
	refs_ns_close(ns);
	refs_volume_close(vol);
	refs_dev_put(dev);
}

/*
 * Copy the root directory's root page to clusters at virtual LCNs that
 * translate there; @self_skew shifts the self LCNs
 * written into the copy (0: right; else a copy that names another place)
 */
static void plant_copy(struct kunit *test, struct rr_vol *rv, u64 self_skew)
{
	struct refs_volume *vol;
	struct refs_dev *dev;
	struct refs_object o;
	u32 cs = rv->b.cluster_size, cpp, ps, i;
	u64 src[4], dst[4], v;
	bool found;
	u8 *page;

	KUNIT_ASSERT_EQ(test, refs_memdev_create(rv->img, rv->bytes, &dev), 0);
	KUNIT_ASSERT_EQ(test, refs_volume_open(dev, NULL, &vol), 0);
	cpp = vol->vbr.clusters_per_page;
	ps = vol->vbr.page_size;
	KUNIT_ASSERT_EQ(test, refs_obj_lookup(vol, 0x600, &o), 0);
	for (i = 0; i < cpp; i++)
		KUNIT_ASSERT_EQ(test, refs_vlcn_to_lcn(&vol->cmap,
						       o.root.lcn[i], &src[i]), 0);
	/*
	 * A place for the copy, from the end of the virtual space: clusters
	 * that translate and hold no page header (the small builder volumes
	 * have no unused stretch; a live file's data there is fine here)
	 */
	found = false;
	for (v = 0x10000 - cpp; v > cpp && !found; v -= cpp) {
		for (i = 0; i < cpp; i++)
			if (refs_vlcn_to_lcn(&vol->cmap, v + i, &dst[i]) ||
			    dst[i] >= vol->vbr.clusters || dst[i] < 64 ||
			    !memcmp(rv->img + dst[i] * cs, REFS_SIG_PAGE, 4) ||
			    !memcmp(rv->img + dst[i] * cs, "SUPB", 4) ||
			    !memcmp(rv->img + dst[i] * cs, "CHKP", 4))
				break;
		found = i == cpp;
	}
	KUNIT_ASSERT_TRUE(test, found);
	v += cpp;
	page = malloc(ps);
	KUNIT_ASSERT_NOT_NULL(test, page);
	for (i = 0; i < cpp; i++)
		memcpy(page + (u64)i * cs, rv->img + src[i] * cs, cs);
	for (i = 0; i < 4; i++)
		rb_put64(page + REFS_HDR_SELF_LCN_OFF + 8 * i,
			 i < cpp ? v + i + self_skew : 0);
	rb_put64(page + REFS_HDR_TABLE_LO_OFF, GONE_DIR);
	rb_put64(page + REFS_HDR_CLOCK_OFF, 1);
	for (i = 0; i < cpp; i++)
		memcpy(rv->img + dst[i] * cs, page + (u64)i * cs, cs);
	free(page);
	refs_volume_close(vol);
	refs_dev_put(dev);
}

static void make_vol(struct kunit *test, struct rr_vol *rv, int layout)
{
	struct rb_vol_opts o = { .nobj = 3, .per_leaf = 8, .ns = true,
				 .ns_dirs = true };

	rv->b = rb_layouts[layout];
	if (rv->b.cluster_size == 4096)
		rv->b.clusters = RB_BIG_CLUSTERS;
	rv->img = rb_volume_ex(&rv->b, &o);
	KUNIT_ASSERT_NOT_NULL(test, rv->img);
	rv->bytes = rb_bytes(&rv->b);
}

/* Nothing deleted: nothing found (spec 025 SC-002) */
static void rr_nothing_deleted(struct kunit *test)
{
	struct refs_volume *vol;
	struct refs_dev *dev;
	struct refs_ns *ns;
	struct refs_rr *rr;
	struct refs_rr_stats st;
	struct rr_vol rv;
	int l;

	for (l = 0; l < RB_NLAYOUTS; l++) {
		make_vol(test, &rv, l);
		KUNIT_ASSERT_EQ(test, open_search(test, &rv, &rr, &vol, &ns,
						  &dev), 0);
		refs_rr_stats(rr, &st);
		KUNIT_EXPECT_EQ(test, refs_rr_count(rr), 0);
		KUNIT_EXPECT_GT(test, st.pages, 0);
		KUNIT_EXPECT_GT(test, st.live_files, 0);
		close_all(rr, vol, ns, dev);
		refs_free(rv.img);
	}
}

/* An outdated copy of a directory page: its files found, never trusted */
static void rr_outdated_copy(struct kunit *test)
{
	static char path[4096];
	struct refs_volume *vol;
	struct refs_dev *dev;
	struct refs_ns *ns;
	struct refs_rr *rr;
	struct refs_rr_result r;
	struct rr_vol rv;
	u32 i;
	int l;

	for (l = 0; l < RB_NLAYOUTS; l++) {
		make_vol(test, &rv, l);
		plant_copy(test, &rv, 0);
		KUNIT_ASSERT_EQ(test, open_search(test, &rv, &rr, &vol, &ns,
						  &dev), 0);
		KUNIT_EXPECT_GT(test, refs_rr_count(rr), 0);
		for (i = 0; i < refs_rr_count(rr); i++) {
			const struct refs_rr_file *f = refs_rr_get(rr, i);

			KUNIT_EXPECT_EQ(test, f->dir_id, GONE_DIR);
			KUNIT_EXPECT_EQ(test, f->clock, 1);
			KUNIT_EXPECT_FALSE(test, f->page_verified);
			KUNIT_ASSERT_EQ(test, refs_rr_path(rr, f, path,
							   sizeof(path)), 0);
			KUNIT_EXPECT_EQ(test, strncmp(path, "lost+found/dir-7ff/",
						      19), 0);
			KUNIT_ASSERT_EQ(test, refs_rr_read(rr, f, NULL, NULL,
							   &r), 0);
			/* its data is a live file's: never complete */
			KUNIT_EXPECT_NE(test, r.status, REFS_RR_COMPLETE);
			if (r.status == REFS_RR_UNVERIFIED)
				KUNIT_EXPECT_TRUE(test, r.resident ||
						  !r.size || !r.good);
		}
		close_all(rr, vol, ns, dev);
		refs_free(rv.img);
	}
}

/* A copy whose self LCNs name another place is not taken (F-FOR-003) */
static void rr_wrong_place(struct kunit *test)
{
	struct refs_volume *vol;
	struct refs_dev *dev;
	struct refs_ns *ns;
	struct refs_rr *rr;
	struct rr_vol rv;
	int l;

	for (l = 0; l < RB_NLAYOUTS; l++) {
		make_vol(test, &rv, l);
		plant_copy(test, &rv, 1);
		KUNIT_ASSERT_EQ(test, open_search(test, &rv, &rr, &vol, &ns,
						  &dev), 0);
		KUNIT_EXPECT_EQ(test, refs_rr_count(rr), 0);
		close_all(rr, vol, ns, dev);
		refs_free(rv.img);
	}
}

static struct kunit_case refs_recover_test_cases[] = {
	KUNIT_CASE(rr_nothing_deleted),
	KUNIT_CASE(rr_outdated_copy),
	KUNIT_CASE(rr_wrong_place),
	{}
};

static struct kunit_suite refs_recover_test_suite = {
	.name = "refs_recover",
	.test_cases = refs_recover_test_cases,
};

kunit_test_suite(refs_recover_test_suite);
