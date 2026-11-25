// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_efs.c - the $EFS metadata of an encrypted file (spec 017 T001,
 * T010; docs/format/features.md F-FEAT-042 to F-FEAT-047, F-FEAT-065 to
 * F-FEAT-068).
 *
 * $EFS is a 0x100 attribute named "$EFS" (F-FEAT-042) whose value has the
 * usual header (F-REC-043): body length at +0x04, body offset 0x0C. Two
 * body forms are read, the ones verified on Windows volumes:
 *
 * - version 2 (F-FEAT-043, F-FEAT-065, F-FEAT-066): a header, a list of
 *   data decryption fields (DDF, the users) and optionally a list of data
 *   recovery fields (DRF, the recovery agents); every entry names a
 *   certificate (SHA-1 thumbprint) and holds the file key block wrapped
 *   with that certificate's RSA key;
 * - version 4 (F-FEAT-068, ECC user keys): a tree of items; the file key
 *   and the IV start values are wrapped (AES key wrap) under a file master
 *   key, which each entry wraps for its protector. Entries with an RSA
 *   protector (type 2) can be opened; others are kept as entries that
 *   refuse (the ECC key agreement is not known).
 *
 * Everything else (versions 1, 3, 5 and 6, entry flags other than 0, other
 * credential types) is refused per file (Principle II). Every offset and
 * length is checked; the parts an entry is made of must lie inside their
 * parent and must not overlap each other.
 */

#include "refs_efs.h"
#include "refs_le.h"
#include "refs_util.h"

/* Value header (F-REC-043) */
#define VAL_HDR			0x0C
#define VAL_BODY_LEN_OFF	0x04
#define VAL_BODY_OFF_OFF	0x08

/* Body (F-FEAT-043) */
#define EFS_LEN_OFF		0x00
#define EFS_VERSION_OFF		0x08
#define EFS_VERSION		2
#define EFS_VERSION_V4		4	/* F-FEAT-068 */
#define EFS_DDF_OFF		0x40
#define EFS_DRF_OFF		0x44
#define EFS_HDR			0x54	/* the DDF list follows */

/* A list: u32 count, then the entries back to back */
#define LIST_HDR		4

/* An entry; offsets from the entry start */
#define ENT_LEN_OFF		0x00
#define ENT_CRED_OFF		0x04
#define ENT_KEY_LEN_OFF		0x08
#define ENT_KEY_OFF		0x0C
#define ENT_FLAGS_OFF		0x10	/* 0: RSA (F-FEAT-065) */
#define ENT_HDR			0x14

/* Credential block; offsets from the block start */
#define CRED_LEN_OFF		0x00
#define CRED_TYPE_OFF		0x08
#define CRED_TYPE_THUMB		3
#define CRED_TB_LEN_OFF		0x0C
#define CRED_TB_OFF		0x10
#define CRED_HDR		0x14

/* The file key block after unwrapping (F-FEAT-044) */
#define FEK_KEYLEN_OFF		0x00
#define FEK_BITS_OFF		0x04
#define FEK_ALG_OFF		0x08
#define FEK_ZERO_OFF		0x0C
#define FEK_KEY_OFF		0x10
#define FEK_ALG_AES256		0x6610

/* Version 4 (F-FEAT-068); offsets from the body start */
#define V4_DDF_OFF		0x20
#define V4_DRF_OFF		0x24
#define V4_KEYINFO		0x28	/* the file key info item */
#define ITEM_HDR		8	/* u16 size, role, type, flags */
#define ITEM_SIZE_OFF		0
#define ITEM_ROLE_OFF		2
#define ITEM_TYPE_OFF		4
#define ITEM_DATA		1	/* u32 kind, then the bytes */
#define ITEM_ENTRY		3	/* u16 protector type, u16, then items */
#define ITEM_KEYINFO		6	/* u32 algorithm ID, then items */
#define ROLE_THUMB		1	/* data kind 2 */
#define ROLE_KEY		2	/* type 2 protector: data kind 3 */
#define ROLE_WFEK		0xA	/* data kind 4 */
#define ROLE_WIV		0xB	/* data kind 4 */
#define KIND_THUMB		2
#define KIND_RSA		3
#define KIND_WRAP		4
#define PROT_RSA		2
#define V4_LIST_HDR		6	/* u32 list size, u16 entry count */

/* The RSA-unwrapped master key block of version 4 (F-FEAT-068) */
#define KDBM_HDR		0x10	/* u32 0x2C, u32 0x2C, u32 ~0, u32 0 */
#define KDBM_MAGIC_OFF		0x10	/* "KDBM", u32 1, u32 key length */
#define KDBM_KEY_OFF		0x1C

/* Thumbprint block; offsets from the block start */
#define TB_THUMB_OFF		0x00
#define TB_THUMB_LEN_OFF	0x04
#define TB_HDR			0x14

static int efs_bad(const char *what)
{
	refs_err_ratelimited("$EFS: %s", what);
	return -REFS_EFSCORRUPTED;
}

static int efs_unsup(const char *what)
{
	refs_err_ratelimited("$EFS: %s not supported", what);
	return -EOPNOTSUPP;
}

/* A part [off, off + len) of an area, after the area's own header */
static bool part_ok(u32 area, u32 hdr, u32 off, u32 len)
{
	return off >= hdr && len && refs_in_bounds(area, off, len);
}

static bool overlap(u32 a, u32 alen, u32 b, u32 blen)
{
	return (u64)a < (u64)b + blen && (u64)b < (u64)a + alen;
}

/* The thumbprint block of a credential block */
static int parse_thumb(const u8 *tb, u32 len, struct refs_efs_entry *e)
{
	u32 off, n;

	if (len < TB_HDR)
		return efs_bad("thumbprint block too short");
	off = refs_le32(tb + TB_THUMB_OFF);
	n = refs_le32(tb + TB_THUMB_LEN_OFF);
	if (n != REFS_EFS_THUMB_LEN)
		return efs_unsup("thumbprint length");
	if (!part_ok(len, TB_HDR, off, n))
		return efs_bad("thumbprint outside its block");
	e->thumb = tb + off;
	return 0;
}

/* The credential block of an entry, @len >= CRED_HDR (its own length) */
static int parse_cred(const u8 *c, u32 len, struct refs_efs_entry *e)
{
	u32 off, n;

	if (refs_le32(c + CRED_TYPE_OFF) != CRED_TYPE_THUMB)
		return efs_unsup("credential type");
	n = refs_le32(c + CRED_TB_LEN_OFF);
	off = refs_le32(c + CRED_TB_OFF);
	if (!part_ok(len, CRED_HDR, off, n))
		return efs_bad("thumbprint block outside the credential block");
	return parse_thumb(c + off, n, e);
}

/* One entry of a version 2 list, @len bytes available at @p */
static int parse_entry(const u8 *p, u32 len, u32 *used,
		       struct refs_efs_entry *e)
{
	u32 elen, coff, clen, koff, klen;

	if (len < ENT_HDR)
		return efs_bad("entry truncated");
	elen = refs_le32(p + ENT_LEN_OFF);
	if (elen < ENT_HDR || elen > len)
		return efs_bad("entry length");
	/* other values: smart-card derived keys (F-FEAT-065) */
	if (refs_le32(p + ENT_FLAGS_OFF))
		return efs_unsup("entry flags");
	coff = refs_le32(p + ENT_CRED_OFF);
	klen = refs_le32(p + ENT_KEY_LEN_OFF);
	koff = refs_le32(p + ENT_KEY_OFF);
	if (coff < ENT_HDR || !refs_in_bounds(elen, coff, CRED_HDR))
		return efs_bad("credential block outside the entry");
	clen = refs_le32(p + coff + CRED_LEN_OFF);
	if (clen < CRED_HDR || !refs_in_bounds(elen, coff, clen))
		return efs_bad("credential block length");
	if (klen > REFS_EFS_KEY_MAX)
		return efs_unsup("wrapped key length");
	if (!part_ok(elen, ENT_HDR, koff, klen))
		return efs_bad("wrapped key outside the entry");
	if (overlap(coff, clen, koff, klen))
		return efs_bad("wrapped key overlaps the credential block");
	e->wrapped = p + koff;
	e->wrapped_len = klen;
	e->prot = REFS_EFS_PROT_FEK;
	*used = elen;
	return parse_cred(p + coff, clen, e);
}

/*
 * A version 2 list at @off (F-FEAT-043, F-FEAT-066): u32 count, at least
 * one entry, entries back to back; *@end is set to the list's end
 */
static int parse_list_v2(struct refs_efs *efs, u32 off, bool drf, u32 *end)
{
	u32 n, i, used;
	int ret;

	if (off < EFS_HDR || !refs_in_bounds(efs->len, off, LIST_HDR))
		return efs_bad("list outside the body");
	n = refs_le32(efs->body + off);
	if (!n)
		return efs_bad("list without entries");
	if (n > REFS_EFS_MAX_ENTRIES - efs->n)
		return efs_unsup("more entries than this reader takes");
	off += LIST_HDR;
	for (i = 0; i < n; i++) {
		struct refs_efs_entry *e = &efs->e[efs->n];

		ret = parse_entry(efs->body + off, efs->len - off, &used, e);
		if (ret)
			return ret;
		e->drf = drf;
		efs->n++;
		off += used;
	}
	*end = off;
	return 0;
}

static int parse_v2(struct refs_efs *efs)
{
	u32 ddf = refs_le32(efs->body + EFS_DDF_OFF);
	u32 drf = refs_le32(efs->body + EFS_DRF_OFF), dend, rend;
	int ret;

	ret = parse_list_v2(efs, ddf, false, &dend);
	if (ret || !drf)
		return ret;
	ret = parse_list_v2(efs, drf, true, &rend);
	/* the two lists do not overlap (F-FEAT-065) */
	if (!ret && overlap(ddf, dend - ddf, drf, rend - drf))
		return efs_bad("DDF and DRF lists overlap");
	return ret;
}

/*
 * An item of version 4 at @off, inside [@off, @end): its size, role and
 * type; the size covers the header (F-FEAT-068)
 */
static int item_at(const struct refs_efs *efs, u32 off, u32 end, u32 *size,
		   u16 *role, u16 *type)
{
	if (off > end || end - off < ITEM_HDR)
		return efs_bad("item truncated");
	*size = refs_le16(efs->body + off + ITEM_SIZE_OFF);
	*role = refs_le16(efs->body + off + ITEM_ROLE_OFF);
	*type = refs_le16(efs->body + off + ITEM_TYPE_OFF);
	if (*size < ITEM_HDR || *size > end - off)
		return efs_bad("item size");
	return 0;
}

/* A data item's bytes: u32 kind, then the data; NULL unless kind and size fit */
static const u8 *item_data(const struct refs_efs *efs, u32 off, u32 size,
			   u32 kind, u32 want)
{
	if (size != ITEM_HDR + 4 + want ||
	    refs_le32(efs->body + off + ITEM_HDR) != kind)
		return NULL;
	return efs->body + off + ITEM_HDR + 4;
}

/* One entry (type 3) of a version 4 list (F-FEAT-068) */
static int parse_entry_v4(struct refs_efs *efs, u32 off, u32 size,
			  struct refs_efs_entry *e)
{
	u32 end = off + size, p = off + ITEM_HDR + 4, isz;
	u16 prot, role, type;
	const u8 *d;
	int ret;

	if (size < ITEM_HDR + 4)
		return efs_bad("entry truncated");
	prot = refs_le16(efs->body + off + ITEM_HDR);
	e->prot = prot == PROT_RSA ? REFS_EFS_PROT_MASTER : REFS_EFS_PROT_UNSUP;
	for (; p < end; p += isz) {
		ret = item_at(efs, p, end, &isz, &role, &type);
		if (ret)
			return ret;
		if (type != ITEM_DATA)
			continue;
		if (role == ROLE_THUMB) {
			d = item_data(efs, p, isz, KIND_THUMB, REFS_EFS_THUMB_LEN);
			if (!d || e->thumb)
				return efs_bad("thumbprint item");
			e->thumb = d;
		} else if (role == ROLE_KEY && prot == PROT_RSA) {
			if (e->wrapped || isz < ITEM_HDR + 5 ||
			    refs_le32(efs->body + p + ITEM_HDR) != KIND_RSA)
				return efs_bad("wrapped master key item");
			e->wrapped_len = isz - ITEM_HDR - 4;
			if (e->wrapped_len > REFS_EFS_KEY_MAX)
				return efs_unsup("wrapped key length");
			e->wrapped = efs->body + p + ITEM_HDR + 4;
		}
	}
	if (!e->thumb)
		return efs_bad("entry without a thumbprint");
	if (prot == PROT_RSA && !e->wrapped)
		return efs_bad("RSA entry without its wrapped key");
	return 0;
}

/* A version 4 list: u32 list size, u16 entry count, then type 3 items */
static int parse_list_v4(struct refs_efs *efs, u32 off, bool drf, u32 *end)
{
	u32 lsize, n, i, p, isz;
	u16 role, type;
	int ret;

	if (off < V4_KEYINFO || !refs_in_bounds(efs->len, off, V4_LIST_HDR))
		return efs_bad("list outside the body");
	lsize = refs_le32(efs->body + off);
	n = refs_le16(efs->body + off + 4);
	if (lsize < V4_LIST_HDR || !refs_in_bounds(efs->len, off, lsize))
		return efs_bad("list size");
	if (!n)
		return efs_bad("list without entries");
	if (n > REFS_EFS_MAX_ENTRIES - efs->n)
		return efs_unsup("more entries than this reader takes");
	for (i = 0, p = off + V4_LIST_HDR; i < n; i++, p += isz) {
		struct refs_efs_entry *e = &efs->e[efs->n];

		ret = item_at(efs, p, off + lsize, &isz, &role, &type);
		if (ret)
			return ret;
		if (type != ITEM_ENTRY)
			return efs_bad("list item is not an entry");
		ret = parse_entry_v4(efs, p, isz, e);
		if (ret)
			return ret;
		e->drf = drf;
		efs->n++;
	}
	*end = off + lsize;
	return 0;
}

/* The file key info item at +0x28 (F-FEAT-068): AES-256, both wrapped values */
static int parse_keyinfo(struct refs_efs *efs, u32 *end)
{
	u32 size, p, isz;
	u16 role, type;
	int ret;

	ret = item_at(efs, V4_KEYINFO, efs->len, &size, &role, &type);
	if (ret)
		return ret;
	if (type != ITEM_KEYINFO || size < ITEM_HDR + 4)
		return efs_bad("file key info item");
	if (refs_le32(efs->body + V4_KEYINFO + ITEM_HDR) != FEK_ALG_AES256)
		return efs_unsup("file key algorithm");	/* F-FEAT-067 */
	*end = V4_KEYINFO + size;
	for (p = V4_KEYINFO + ITEM_HDR + 4; p < *end; p += isz) {
		ret = item_at(efs, p, *end, &isz, &role, &type);
		if (ret)
			return ret;
		if (type != ITEM_DATA)
			continue;
		if (role == ROLE_WFEK && !efs->wfek)
			efs->wfek = item_data(efs, p, isz, KIND_WRAP,
					      REFS_EFS_V4_WFEK_LEN);
		else if (role == ROLE_WIV && !efs->wiv)
			efs->wiv = item_data(efs, p, isz, KIND_WRAP,
					     REFS_EFS_V4_WIV_LEN);
	}
	if (!efs->wfek || !efs->wiv)
		return efs_bad("file key info without its wrapped key and IV");
	return 0;
}

static int parse_v4(struct refs_efs *efs)
{
	u32 ddf = refs_le32(efs->body + V4_DDF_OFF);
	u32 drf = refs_le32(efs->body + V4_DRF_OFF), kend, dend, rend;
	int ret;

	ret = parse_keyinfo(efs, &kend);
	if (ret)
		return ret;
	if (ddf < kend)
		return efs_bad("DDF list overlaps the file key info");
	ret = parse_list_v4(efs, ddf, false, &dend);
	if (ret || !drf)
		return ret;
	if (drf < kend)
		return efs_bad("DRF list overlaps the file key info");
	ret = parse_list_v4(efs, drf, true, &rend);
	if (!ret && overlap(ddf, dend - ddf, drf, rend - drf))
		return efs_bad("DDF and DRF lists overlap");
	return ret;
}

static int parse_body(struct refs_efs *efs)
{
	if (efs->len < V4_KEYINFO)
		return efs_bad("body too short");
	if (refs_le32(efs->body + EFS_LEN_OFF) != efs->len)
		return efs_bad("body length");
	efs->version = refs_le32(efs->body + EFS_VERSION_OFF);
	if (efs->version == EFS_VERSION_V4)
		return parse_v4(efs);
	/* 1 and 3 are not verified, 5 and 6 have other layouts (F-FEAT-065) */
	if (efs->version != EFS_VERSION)
		return efs_unsup("version");
	if (efs->len < EFS_HDR + LIST_HDR)
		return efs_bad("body too short");
	return parse_v2(efs);
}

/**
 * refs_efs_parse() - check and index the value of a $EFS attribute
 * @val: the whole value (header and body)
 * @len: its length
 * @efs: result; release with refs_efs_free(). On success it owns a copy of
 *	the body, so @val may go away.
 *
 * Return: 0, -ENOMEM, -EOPNOTSUPP (a form outside F-FEAT-043, a DRF list
 * or more than one DDF entry: Q-013) or -REFS_EFSCORRUPTED.
 */
int refs_efs_parse(const u8 *val, u32 len, struct refs_efs *efs)
{
	u32 off, n;
	int ret;

	memset(efs, 0, sizeof(*efs));
	if (len < VAL_HDR)
		return efs_bad("value shorter than its header");
	n = refs_le32(val + VAL_BODY_LEN_OFF);
	off = refs_le16(val + VAL_BODY_OFF_OFF);
	if (off != VAL_HDR || !refs_in_bounds(len, off, n))
		return efs_bad("value header");
	efs->body = refs_alloc(n ? n : 1);
	if (!efs->body)
		return -ENOMEM;
	memcpy(efs->body, val + off, n);
	efs->len = n;
	ret = parse_body(efs);
	if (ret)
		refs_efs_free(efs);
	return ret;
}

/**
 * refs_efs_free() - release a parsed $EFS
 * @efs: as refs_efs_parse() filled it, or zeroed
 */
void refs_efs_free(struct refs_efs *efs)
{
	refs_free(efs->body);
	memset(efs, 0, sizeof(*efs));
}

/**
 * refs_efs_fek_parse() - check an unwrapped file key block (F-FEAT-044)
 * @blob: the RSA-decrypted block
 * @len: its length
 * @key: set to the REFS_EFS_AES_KEY-byte AES-256 key inside @blob
 *
 * With PKCS#1 v1.5 a wrong key can "decrypt" to random bytes, so the
 * whole structure is checked: 48 bytes, key length 32, 32 at +0x04 and
 * 0 at +0x0C, then the algorithm 0x6610 (AES-256). No cryptography here.
 *
 * Return: 0, -EOPNOTSUPP for a well-formed 32-byte key of another
 * algorithm (Q-013), or -REFS_EFSCORRUPTED (not a file key block: a wrong key or a
 * damaged entry).
 */
int refs_efs_fek_parse(const u8 *blob, u32 len, const u8 **key)
{
	*key = NULL;
	if (len != REFS_EFS_FEK_LEN || refs_le32(blob + FEK_ZERO_OFF) ||
	    refs_le32(blob + FEK_KEYLEN_OFF) != REFS_EFS_AES_KEY ||
	    refs_le32(blob + FEK_BITS_OFF) != REFS_EFS_AES_KEY)
		return -REFS_EFSCORRUPTED;
	if (refs_le32(blob + FEK_ALG_OFF) != FEK_ALG_AES256)
		return -EOPNOTSUPP;
	*key = blob + FEK_KEY_OFF;
	return 0;
}

/**
 * refs_efs_master_parse() - check an RSA-unwrapped version 4 master key
 *	block (F-FEAT-068)
 * @blob: the RSA-decrypted block
 * @len: its length
 * @key: set to the 32-byte file master key inside @blob
 *
 * 64 bytes: u32 0x2C, u32 0x2C, u32 0xFFFFFFFF, u32 0, "KDBM", u32 1,
 * u32 32, the key, 4 zero bytes. Anything else is not a master key block
 * (a wrong key or a damaged entry). No cryptography here.
 *
 * Return: 0 or -REFS_EFSCORRUPTED.
 */
int refs_efs_master_parse(const u8 *blob, u32 len, const u8 **key)
{
	static const u8 magic[4] = { 'K', 'D', 'B', 'M' };

	*key = NULL;
	if (len != REFS_EFS_V4_MASTER_LEN || refs_le32(blob) != 0x2C ||
	    refs_le32(blob + 4) != 0x2C || refs_le32(blob + 8) != 0xFFFFFFFF ||
	    refs_le32(blob + 12) ||
	    memcmp(blob + KDBM_MAGIC_OFF, magic, sizeof(magic)) ||
	    refs_le32(blob + KDBM_MAGIC_OFF + 4) != 1 ||
	    refs_le32(blob + KDBM_MAGIC_OFF + 8) != REFS_EFS_AES_KEY ||
	    refs_le32(blob + KDBM_KEY_OFF + REFS_EFS_AES_KEY))
		return -REFS_EFSCORRUPTED;
	*key = blob + KDBM_KEY_OFF;
	return 0;
}

/**
 * refs_efs_is_attr() - whether an attribute is the $EFS one
 * @a: an attribute of a record
 *
 * Return: true for a 0x100 attribute named "$EFS" (F-FEAT-042).
 */
bool refs_efs_is_attr(const struct refs_attr *a)
{
	static const u8 name[8] = { '$', 0, 'E', 0, 'F', 0, 'S', 0 };

	return a->type == REFS_ATTR_LOGGED && a->name_len == 4 &&
	       !memcmp(a->name, name, sizeof(name));
}

struct efs_find {
	struct refs_efs *efs;
	bool found;
	int ret;
};

static int efs_attr(void *ctx, const struct refs_attr *a)
{
	struct efs_find *f = ctx;

	if (!refs_efs_is_attr(a))
		return 0;
	if (f->found) {
		refs_efs_free(f->efs);
		f->ret = efs_bad("attribute twice");
		return REFS_ITER_STOP;
	}
	f->found = true;
	f->ret = refs_efs_parse(a->val, a->len, f->efs);
	return f->ret ? REFS_ITER_STOP : 0;
}

/**
 * refs_efs_read_rec() - the $EFS of a record
 * @vol: the volume
 * @rv: the record (refs_ns_record())
 * @efs: result; release with refs_efs_free()
 *
 * Return: 0, -ENOENT when the record has no $EFS, or as refs_efs_parse().
 */
int refs_efs_read_rec(struct refs_volume *vol, const struct refs_recval *rv,
		      struct refs_efs *efs)
{
	struct efs_find f = { .efs = efs };
	int ret;

	memset(efs, 0, sizeof(*efs));
	ret = refs_attr_iter(vol, rv, efs_attr, &f);
	if (!ret)
		ret = f.ret;
	if (!ret && !f.found)
		ret = -ENOENT;
	if (ret)
		refs_efs_free(efs);
	return ret;
}
