// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_efs_test.c - KUnit tests for the $EFS parser (spec 017 T001;
 * F-FEAT-042 to F-FEAT-047): a $EFS value built by hand in the layout of
 * F-FEAT-043, and every check and refusal of refs_efs_parse(). Invented
 * thumbprints and keys only.
 */
#include <kunit/test.h>

#include "../refs_efs.h"
#include "../refs_le.h"
#include "../refs_util.h"
#include "refs_build.h"

/* Layout of the test value; offsets as F-FEAT-043 gives them */
#define V_HDR		0x0C		/* value header (F-REC-043) */
#define B_DDF		0x54		/* DDF list */
#define B_ENT		(B_DDF + 4)	/* the entry */
#define E_CRED		0x14		/* credential block in the entry */
#define C_SID		0x14		/* owner SID in the block (28 bytes) */
#define C_TB		0x30		/* thumbprint block in the block */
#define T_THUMB		0x14		/* thumbprint in the thumbprint block */
#define TB_LEN		(T_THUMB + REFS_EFS_THUMB_LEN)
#define CRED_LEN	(C_TB + TB_LEN)
#define E_KEY		RB_EFS_ENT_KEY	/* wrapped key in the entry */
#define KEY_LEN		0x100
#define ENT_LEN		RB_EFS_ENT_LEN(KEY_LEN)
#define BODY_LEN	RB_EFS_BODY_LEN(KEY_LEN)
#define VAL_LEN		RB_EFS_VAL_LEN(KEY_LEN)

/* Absolute positions in the value */
#define AB(off)		(V_HDR + (off))
#define AE(off)		AB(B_ENT + (off))
#define AC(off)		AE(E_CRED + (off))
#define AT(off)		AC(C_TB + (off))

static void put32(u8 *p, u32 v)
{
	p[0] = v;
	p[1] = v >> 8;
	p[2] = v >> 16;
	p[3] = v >> 24;
}

static void efs_build(u8 *v)
{
	u8 thumb[REFS_EFS_THUMB_LEN], key[KEY_LEN];
	int i;

	for (i = 0; i < REFS_EFS_THUMB_LEN; i++)
		thumb[i] = 0xA0 + i;
	for (i = 0; i < KEY_LEN; i++)
		key[i] = i;
	rb_efs_value(v, thumb, key, KEY_LEN);
}

static void efs_valid(struct kunit *test)
{
	static u8 v[VAL_LEN + 8];
	struct refs_efs efs;

	efs_build(v);
	KUNIT_ASSERT_EQ(test, refs_efs_parse(v, VAL_LEN, &efs), 0);
	KUNIT_EXPECT_EQ(test, efs.n, 1U);
	KUNIT_EXPECT_EQ(test, efs.len, (u32)BODY_LEN);
	KUNIT_EXPECT_EQ(test, efs.e[0].wrapped_len, (u32)KEY_LEN);
	KUNIT_EXPECT_EQ(test, efs.e[0].thumb[0], 0xA0);
	KUNIT_EXPECT_EQ(test, efs.e[0].thumb[19], 0xB3);
	KUNIT_EXPECT_EQ(test, efs.e[0].wrapped[0], 0);
	KUNIT_EXPECT_EQ(test, efs.e[0].wrapped[KEY_LEN - 1], 0xFF);
	/* the result owns a copy: the value may go away */
	KUNIT_EXPECT_TRUE(test, efs.e[0].thumb < efs.body + efs.len &&
			  efs.e[0].thumb >= efs.body);
	refs_efs_free(&efs);
	KUNIT_EXPECT_NULL(test, efs.body);

	/* slack after the body is ignored (F-REC-079) */
	efs_build(v);
	KUNIT_ASSERT_EQ(test, refs_efs_parse(v, VAL_LEN + 8, &efs), 0);
	refs_efs_free(&efs);
}

struct efs_case {
	const char *what;
	u32 at;		/* absolute offset in the value */
	u32 val;	/* u32 written there */
	int ret;
};

#define BAD	(-REFS_EFSCORRUPTED)
#define UNSUP	(-EOPNOTSUPP)

static const struct efs_case efs_cases[] = {
	/* value header */
	{ "body offset", 0x08, 0x10, BAD },
	{ "body longer than the value", 0x04, BODY_LEN + 1, BAD },
	/* body */
	{ "body length field", AB(0x00), BODY_LEN - 4, BAD },
	{ "version 3", AB(0x08), 3, UNSUP },
	{ "version 5", AB(0x08), 5, UNSUP },
	{ "version 4 without its items", AB(0x08), 4, BAD },
	{ "DRF list over the DDF list", AB(0x44), B_DDF, BAD },
	{ "DDF list inside the header", AB(0x40), 0x50, BAD },
	{ "DDF list outside the body", AB(0x40), BODY_LEN - 2, BAD },
	{ "no DDF entry", AB(B_DDF), 0, BAD },
	{ "two DDF entries, one there", AB(B_DDF), 2, BAD },
	{ "huge DDF count", AB(B_DDF), 0xFFFFFFFF, UNSUP },
	/* entry */
	{ "entry shorter than its header", AE(0x00), 0x10, BAD },
	{ "entry longer than the list", AE(0x00), ENT_LEN + 1, BAD },
	{ "credential block in the entry header", AE(0x04), 0x10, BAD },
	{ "credential block outside the entry", AE(0x04), ENT_LEN - 8, BAD },
	{ "credential block length", AC(0x00), ENT_LEN, BAD },
	{ "credential block too short", AC(0x00), 0x10, BAD },
	{ "wrapped key length 0", AE(0x08), 0, BAD },
	{ "wrapped key too long", AE(0x08), REFS_EFS_KEY_MAX + 1, UNSUP },
	{ "wrapped key outside the entry", AE(0x0C), ENT_LEN - 0x80, BAD },
	{ "wrapped key in the entry header", AE(0x0C), 0x08, BAD },
	{ "wrapped key overlaps the credentials", AE(0x0C), E_CRED + 8, BAD },
	{ "offset overflow", AE(0x0C), 0xFFFFFFF0, BAD },
	{ "entry flags (smart card, F-FEAT-065)", AE(0x10), 1, UNSUP },
	/* credential block */
	{ "credential type", AC(0x08), 2, UNSUP },
	{ "thumbprint block outside", AC(0x10), CRED_LEN - 4, BAD },
	{ "thumbprint block in the header", AC(0x10), 0x08, BAD },
	{ "thumbprint block too short", AC(0x0C), 0x10, BAD },
	/* thumbprint block */
	{ "thumbprint length", AT(0x04), 32, UNSUP },
	{ "thumbprint outside its block", AT(0x00), TB_LEN - 8, BAD },
	{ "thumbprint in the header", AT(0x00), 0x04, BAD },
};

static void efs_refusals(struct kunit *test)
{
	static u8 v[VAL_LEN];
	struct refs_efs efs;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(efs_cases); i++) {
		const struct efs_case *c = &efs_cases[i];

		efs_build(v);
		put32(v + c->at, c->val);
		KUNIT_EXPECT_EQ_MSG(test, refs_efs_parse(v, VAL_LEN, &efs),
				    c->ret, "case: %s", c->what);
		KUNIT_EXPECT_NULL(test, efs.body);
	}
}

static void efs_truncated(struct kunit *test)
{
	static u8 v[VAL_LEN];
	struct refs_efs efs;
	u32 n;

	/* every length shorter than the value: refused, never read past */
	for (n = 0; n < VAL_LEN; n++) {
		efs_build(v);
		if (n >= V_HDR) {
			put32(v + 0x04, n - V_HDR);
			if (n >= AB(4))
				put32(v + AB(0x00), n - V_HDR);
		}
		KUNIT_EXPECT_NE(test, refs_efs_parse(v, n, &efs), 0);
	}
}

/* Invented thumbprints and keys for the list cases */
static void ent_data(u8 thumbs[4][REFS_EFS_THUMB_LEN], u8 *key, u32 len)
{
	u32 i, k;

	for (i = 0; i < 4; i++)
		for (k = 0; k < REFS_EFS_THUMB_LEN; k++)
			thumbs[i][k] = 0x10 * (i + 1) + k;
	for (k = 0; k < len; k++)
		key[k] = k * 7;
}

/*
 * Version 2 with several users and a recovery agent (F-FEAT-066): every
 * entry of both lists, DDF first, the DRF entries marked
 */
static void efs_lists_v2(struct kunit *test)
{
	static u8 v[RB_EFS_MAX], key[256], thumbs[4][REFS_EFS_THUMB_LEN];
	struct rb_efs_ent e[3] = {
		{ thumbs[0], key, 256, 0, false },
		{ thumbs[1], key, 256, 0, false },
		{ thumbs[2], key, 128, 0, true },
	};
	struct refs_efs efs;
	u32 len;

	ent_data(thumbs, key, sizeof(key));
	len = rb_efs_value_v2(v, e, 3);
	KUNIT_ASSERT_EQ(test, refs_efs_parse(v, len, &efs), 0);
	KUNIT_EXPECT_EQ(test, efs.version, 2U);
	KUNIT_EXPECT_EQ(test, efs.n, 3U);
	KUNIT_EXPECT_FALSE(test, efs.e[0].drf);
	KUNIT_EXPECT_FALSE(test, efs.e[1].drf);
	KUNIT_EXPECT_TRUE(test, efs.e[2].drf);
	KUNIT_EXPECT_EQ(test, efs.e[1].thumb[0], 0x20);
	KUNIT_EXPECT_EQ(test, efs.e[2].thumb[0], 0x30);
	KUNIT_EXPECT_EQ(test, efs.e[2].wrapped_len, 128U);
	KUNIT_EXPECT_EQ(test, efs.e[0].prot, REFS_EFS_PROT_FEK);
	refs_efs_free(&efs);

	/* only a DRF entry is not enough: the DDF list has one at least */
	e[0].drf = true;
	e[1].drf = true;
	len = rb_efs_value_v2(v, e, 3);
	KUNIT_EXPECT_EQ(test, refs_efs_parse(v, len, &efs),
			-REFS_EFSCORRUPTED);
}

static const u8 wfek[REFS_EFS_V4_WFEK_LEN] = { 0xF1, 0xF2 };
static const u8 wiv[REFS_EFS_V4_WIV_LEN] = { 0xE1, 0xE2 };

/*
 * Version 4 (F-FEAT-068): the file key info, an ECC user (protector 1,
 * kept as an entry that refuses) and an RSA recovery agent (protector 2)
 */
static void efs_v4(struct kunit *test)
{
	static u8 v[RB_EFS_MAX], key[256], thumbs[4][REFS_EFS_THUMB_LEN];
	struct rb_efs_ent e[2] = {
		{ thumbs[0], key, 40, 1, false },
		{ thumbs[1], key, 256, 2, true },
	};
	struct refs_efs efs;
	u32 len;

	ent_data(thumbs, key, sizeof(key));
	len = rb_efs_value_v4(v, 0x6610, wfek, wiv, e, 2);
	KUNIT_ASSERT_EQ(test, refs_efs_parse(v, len, &efs), 0);
	KUNIT_EXPECT_EQ(test, efs.version, 4U);
	KUNIT_EXPECT_EQ(test, efs.n, 2U);
	KUNIT_EXPECT_EQ(test, efs.e[0].prot, REFS_EFS_PROT_UNSUP);
	KUNIT_EXPECT_NULL(test, efs.e[0].wrapped);
	KUNIT_EXPECT_EQ(test, efs.e[1].prot, REFS_EFS_PROT_MASTER);
	KUNIT_EXPECT_TRUE(test, efs.e[1].drf);
	KUNIT_EXPECT_EQ(test, efs.e[1].wrapped_len, 256U);
	KUNIT_EXPECT_EQ(test, efs.e[1].thumb[0], 0x20);
	KUNIT_EXPECT_EQ(test, efs.wfek[0], 0xF1);
	KUNIT_EXPECT_EQ(test, efs.wiv[1], 0xE2);
	refs_efs_free(&efs);
}

static void efs_v4_refusals(struct kunit *test)
{
	static u8 v[RB_EFS_MAX], key[256], thumbs[4][REFS_EFS_THUMB_LEN];
	struct rb_efs_ent e[1] = { { thumbs[0], key, 256, 2, false } };
	struct refs_efs efs;
	u32 len, n;

	ent_data(thumbs, key, sizeof(key));
	/* AES-128 and the others: not verified (F-FEAT-067) */
	len = rb_efs_value_v4(v, 0x660E, wfek, wiv, e, 1);
	KUNIT_EXPECT_EQ(test, refs_efs_parse(v, len, &efs), -EOPNOTSUPP);
	/* the wrapped IV item of the wrong size */
	len = rb_efs_value_v4(v, 0x6610, wfek, wiv, e, 1);
	v[0x0C + 0x28 + 12 + 52] = 30;
	KUNIT_EXPECT_EQ(test, refs_efs_parse(v, len, &efs),
			-REFS_EFSCORRUPTED);
	/* a list entry of another type */
	len = rb_efs_value_v4(v, 0x6610, wfek, wiv, e, 1);
	v[0x0C + 0x28 + 100 + 6 + 4] = 4;
	KUNIT_EXPECT_EQ(test, refs_efs_parse(v, len, &efs),
			-REFS_EFSCORRUPTED);
	/* an entry item larger than its list */
	len = rb_efs_value_v4(v, 0x6610, wfek, wiv, e, 1);
	v[0x0C + 0x28 + 100 + 6] = 0xFF;
	v[0x0C + 0x28 + 100 + 7] = 0x7F;
	KUNIT_EXPECT_EQ(test, refs_efs_parse(v, len, &efs),
			-REFS_EFSCORRUPTED);
	/* an RSA entry without its wrapped key: thumbprint only */
	len = rb_efs_value_v4(v, 0x6610, wfek, wiv, e, 1);
	v[0x0C + 0x28 + 100 + 6 + 8] = 1;	/* protector 1: no key needed */
	KUNIT_EXPECT_EQ(test, refs_efs_parse(v, len, &efs), 0);
	refs_efs_free(&efs);
	/* every truncation fails cleanly */
	len = rb_efs_value_v4(v, 0x6610, wfek, wiv, e, 1);
	for (n = 0x0C + 0x28; n < len; n += 3) {
		rb_put32(v + 0x04, n - 0x0C);
		rb_put32(v + 0x0C, n - 0x0C);
		KUNIT_EXPECT_NE(test, refs_efs_parse(v, n, &efs), 0);
	}
}

/* The master key block of version 4 (F-FEAT-068) */
static void efs_master_block(struct kunit *test)
{
	u8 b[REFS_EFS_V4_MASTER_LEN];
	const u8 *k;
	int i;

	memset(b, 0, sizeof(b));
	b[0] = 0x2C;
	b[4] = 0x2C;
	memset(b + 8, 0xFF, 4);
	memcpy(b + 16, "KDBM", 4);
	b[20] = 1;
	b[24] = 32;
	for (i = 0; i < 32; i++)
		b[28 + i] = i + 1;
	KUNIT_EXPECT_EQ(test, refs_efs_master_parse(b, sizeof(b), &k), 0);
	KUNIT_EXPECT_PTR_EQ(test, k, (const u8 *)b + 28);
	KUNIT_EXPECT_EQ(test, refs_efs_master_parse(b, 63, &k),
			-REFS_EFSCORRUPTED);
	b[16] = 'X';
	KUNIT_EXPECT_EQ(test, refs_efs_master_parse(b, sizeof(b), &k),
			-REFS_EFSCORRUPTED);
	b[16] = 'K';
	b[60] = 1;	/* the 4 bytes after the key are zero */
	KUNIT_EXPECT_EQ(test, refs_efs_master_parse(b, sizeof(b), &k),
			-REFS_EFSCORRUPTED);
	KUNIT_EXPECT_NULL(test, k);
}

static void efs_attr_name(struct kunit *test)
{
	static const u8 efs_name[8] = { '$', 0, 'E', 0, 'F', 0, 'S', 0 };
	static const u8 other[8] = { '$', 0, 'E', 0, 'F', 0, 'X', 0 };
	struct refs_attr a = { .type = REFS_ATTR_LOGGED, .name = efs_name,
			       .name_len = 4 };

	KUNIT_EXPECT_TRUE(test, refs_efs_is_attr(&a));
	a.type = REFS_ATTR_STREAM;
	KUNIT_EXPECT_FALSE(test, refs_efs_is_attr(&a));
	a.type = REFS_ATTR_LOGGED;
	a.name = other;
	KUNIT_EXPECT_FALSE(test, refs_efs_is_attr(&a));
	a.name = efs_name;
	a.name_len = 3;
	KUNIT_EXPECT_FALSE(test, refs_efs_is_attr(&a));
}

static struct kunit_case refs_efs_test_cases[] = {
	KUNIT_CASE(efs_valid),
	KUNIT_CASE(efs_refusals),
	KUNIT_CASE(efs_truncated),
	KUNIT_CASE(efs_attr_name),
	KUNIT_CASE(efs_lists_v2),
	KUNIT_CASE(efs_v4),
	KUNIT_CASE(efs_v4_refusals),
	KUNIT_CASE(efs_master_block),
	{}
};

static struct kunit_suite refs_efs_test_suite = {
	.name = "refs_efs",
	.test_cases = refs_efs_test_cases,
};

kunit_test_suite(refs_efs_test_suite);
