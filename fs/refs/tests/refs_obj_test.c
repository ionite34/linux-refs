// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_obj_test.c - KUnit tests for the object table (F-OBJ-001 to
 * F-OBJ-012, F-BTREE-020; spec 003 FR-070, FR-071). Test data is invented.
 */
#include <kunit/test.h>

#include "../refs_le.h"
#include "../refs_obj.h"
#include "../refs_util.h"
#include "refs_build.h"

/* Object table shapes: objects, rows per leaf (3 per leaf: two levels) */
static const struct rb_vol_opts shapes[2] = {
	{ .nobj = 3, .per_leaf = 8 },
	{ .nobj = RB_MAX_OBJ, .per_leaf = 3, .no_globals = true },
};

struct ids {
	u64 id[RB_MAX_OBJ + 1];
	u32 n;
};

static int collect(void *ctx, const struct refs_object *o)
{
	struct ids *c = ctx;

	if (c->n > RB_MAX_OBJ)
		return -EINVAL;
	c->id[c->n++] = o->id;
	return 0;
}

static int open_vol(const struct refs_bparams *bp, const struct rb_vol_opts *o,
		    struct refs_dev **dev, struct refs_volume **vol)
{
	int ret = rb_volume_ex_dev(bp, o, dev);

	if (!ret)
		ret = refs_volume_open(*dev, NULL, vol);
	return ret;
}

static void obj_lookup_and_iter(struct kunit *test)
{
	static const u64 absent[] = { 0, 0x10, 0x501, 0x601, 0x705, U64_MAX };
	unsigned int i, s, j;

	for (i = 0; i < RB_NLAYOUTS; i++) {
		for (s = 0; s < 2; s++) {
			const struct refs_bparams *bp = &rb_layouts[i];
			struct refs_volume *vol = NULL;
			struct refs_dev *dev = NULL;
			struct refs_object o;
			struct ids c = {};
			u32 schema;

			KUNIT_ASSERT_EQ(test, open_vol(bp, &shapes[s], &dev, &vol), 0);
			KUNIT_EXPECT_EQ(test, refs_obj_iter(vol, collect, &c), 0);
			KUNIT_ASSERT_EQ(test, c.n, shapes[s].nobj);
			for (j = 0; j < c.n; j++) {
				KUNIT_EXPECT_EQ(test, c.id[j], rb_obj_ids[j]);
				KUNIT_ASSERT_EQ(test, refs_obj_lookup(vol, rb_obj_ids[j],
								      &o), 0);
				KUNIT_EXPECT_EQ(test, o.id, rb_obj_ids[j]);
				/* virtual LCNs inside container 3 (F-OBJ-010) */
				KUNIT_EXPECT_GE(test, o.root.lcn[0],
						RB_CONT3_START + RB_CONT3_VDELTA);
				KUNIT_EXPECT_EQ(test, o.root.csum_type, REFS_CSUM_CRC64);
				KUNIT_ASSERT_EQ(test, refs_obj_schema(vol, &o, &schema),
						0);
				KUNIT_EXPECT_EQ(test, schema, rb_obj_schema(o.id));
			}
			for (j = 0; j < ARRAY_SIZE(absent); j++)
				KUNIT_EXPECT_EQ(test, refs_obj_lookup(vol, absent[j],
								      &o), -ENOENT);
			refs_volume_close(vol);
			refs_dev_put(dev);
		}
	}
}

/* A copy of one object table row, to change and parse again */
struct rowcopy {
	u8 key[16];
	u8 val[RB_TREE_MAX_VAL];
	struct refs_row row;
};

static int copy_row(void *ctx, const struct refs_row *row)
{
	struct rowcopy *rc = ctx;

	if (row->key_len != 16 || row->val_len > sizeof(rc->val))
		return -EINVAL;
	memcpy(rc->key, row->key, 16);
	memcpy(rc->val, row->val, row->val_len);
	rc->row = *row;
	rc->row.key = rc->key;
	rc->row.val = rc->val;
	return 0;
}

static int get_row(struct refs_volume *vol, u64 id, struct rowcopy *rc)
{
	u8 key[16];

	rb_obj_key(key, id);
	return refs_pair_lookup(&vol->objtab, key, 16, copy_row, rc);
}

static void obj_parse_layouts_and_refusals(struct kunit *test)
{
	unsigned int i;

	for (i = 0; i < RB_NLAYOUTS; i++) {
		const struct refs_bparams *bp = &rb_layouts[i];
		bool v314 = bp->minor >= 14;
		u32 cpp = rb_cpp(bp), len;
		struct refs_volume *vol = NULL;
		struct refs_dev *dev = NULL;
		struct refs_object o;
		struct rowcopy rc;

		KUNIT_ASSERT_EQ(test, open_vol(bp, NULL, &dev, &vol), 0);

		/* value sizes of the layouts (F-OBJ-012): no payload, payload */
		KUNIT_ASSERT_EQ(test, get_row(vol, 0x500, &rc), 0);
		KUNIT_EXPECT_EQ(test, rc.row.val_len, v314 ? 80 : 240);
		KUNIT_EXPECT_EQ(test, refs_obj_parse(&rc.row, cpp, &o), 0);
		KUNIT_ASSERT_EQ(test, get_row(vol, 0x520, &rc), 0);
		len = rc.row.val_len;
		KUNIT_EXPECT_EQ(test, len, v314 ? 88 : 248);
		KUNIT_EXPECT_EQ(test, refs_obj_parse(&rc.row, cpp, &o), 0);
		KUNIT_EXPECT_EQ(test, o.id, 0x520);

		rb_put32(rc.val + REFS_OBJ_FORMAT_OFF, 3);
		KUNIT_EXPECT_EQ(test, refs_obj_parse(&rc.row, cpp, &o), -EOPNOTSUPP);
		get_row(vol, 0x520, &rc);
		rb_put32(rc.val + REFS_OBJ_POS_A_OFF, 0x20);
		KUNIT_EXPECT_EQ(test, refs_obj_parse(&rc.row, cpp, &o), -EOPNOTSUPP);
		get_row(vol, 0x520, &rc);
		rc.row.val_len = 0x10;
		KUNIT_EXPECT_EQ(test, refs_obj_parse(&rc.row, cpp, &o),
				-REFS_EFSCORRUPTED);
		rc.row.val_len = 0x40;	/* root reference cut off */
		KUNIT_EXPECT_EQ(test, refs_obj_parse(&rc.row, cpp, &o),
				-REFS_EFSCORRUPTED);
		get_row(vol, 0x520, &rc);
		rb_put32(rc.val + REFS_OBJ_PAYLOAD_OFF, len - 4);
		KUNIT_EXPECT_EQ(test, refs_obj_parse(&rc.row, cpp, &o),
				-REFS_EFSCORRUPTED);
		get_row(vol, 0x520, &rc);
		rc.val[0x20 + REFS_REF_CSUM_TYPE_OFF] = 0;
		KUNIT_EXPECT_EQ(test, refs_obj_parse(&rc.row, cpp, &o),
				-REFS_EFSCORRUPTED);
		get_row(vol, 0x520, &rc);
		rc.key[0] = 1;	/* high half of the key (F-OBJ-002) */
		KUNIT_EXPECT_EQ(test, refs_obj_parse(&rc.row, cpp, &o),
				-REFS_EFSCORRUPTED);
		rc.row.key_len = 8;
		KUNIT_EXPECT_EQ(test, refs_obj_parse(&rc.row, cpp, &o),
				-REFS_EFSCORRUPTED);
		refs_volume_close(vol);
		refs_dev_put(dev);
	}
}

static struct kunit_case refs_obj_test_cases[] = {
	KUNIT_CASE(obj_lookup_and_iter),
	KUNIT_CASE(obj_parse_layouts_and_refusals),
	{}
};

static struct kunit_suite refs_obj_test_suite = {
	.name = "refs_obj",
	.test_cases = refs_obj_test_cases,
};

kunit_test_suite(refs_obj_test_suite);
