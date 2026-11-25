/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_efs.h - the $EFS metadata of an encrypted file (spec 017;
 * docs/format/features.md F-FEAT-039 to F-FEAT-047, F-FEAT-065 to
 * F-FEAT-068). No cryptography: the core only parses $EFS and hands
 * ciphertext to a decryptor that userspace provides (struct refs_efs_ops);
 * the kernel never sets one.
 */
#ifndef REFS_EFS_H
#define REFS_EFS_H

#include "refs_attr.h"

#define REFS_EFS_THUMB_LEN	20	/* SHA-1 thumbprint (F-FEAT-043) */
#define REFS_EFS_UNIT		512	/* cipher unit (F-FEAT-045) */
#define REFS_EFS_KEY_MAX	1024	/* wrapped key: up to 8192-bit RSA */
#define REFS_EFS_FEK_LEN	48	/* the unwrapped file key block (F-FEAT-044) */
#define REFS_EFS_AES_KEY	32	/* AES-256 */
#define REFS_EFS_MAX_ENTRIES	16	/* DDF and DRF entries together */

/* Version 4 (F-FEAT-068): AES key wrap (RFC 3394) adds 8 bytes */
#define REFS_EFS_V4_MASTER_LEN	64	/* the RSA-unwrapped master key block */
#define REFS_EFS_V4_WFEK_LEN	40	/* the wrapped file key */
#define REFS_EFS_V4_WIV_LEN	24	/* the wrapped IV start values */

/* How an entry's key is wrapped */
enum refs_efs_prot {
	REFS_EFS_PROT_FEK,	/* version 2: RSA, file key block (F-FEAT-044) */
	REFS_EFS_PROT_MASTER,	/* version 4 type 2: RSA, master key (F-FEAT-068) */
	REFS_EFS_PROT_UNSUP,	/* version 4 type 1 (ECC) or another: refused */
};

/**
 * struct refs_efs_entry - one data decryption or recovery field
 *	(F-FEAT-043, F-FEAT-066, F-FEAT-068)
 * @thumb: SHA-1 thumbprint of the certificate it was made for
 *	(REFS_EFS_THUMB_LEN bytes)
 * @wrapped: the wrapped key, as stored (byte-reversed, F-FEAT-044);
 *	NULL for REFS_EFS_PROT_UNSUP
 * @wrapped_len: its length (the RSA modulus size)
 * @prot: enum refs_efs_prot
 * @drf: from the data recovery list (a recovery agent)
 */
struct refs_efs_entry {
	const u8 *thumb;
	const u8 *wrapped;
	u32 wrapped_len;
	u8 prot;
	bool drf;
};

/**
 * struct refs_efs - the parsed $EFS of a file
 * @version: 2 or 4 (F-FEAT-065, F-FEAT-068)
 * @n: number of entries, DDF first, then DRF (1 to REFS_EFS_MAX_ENTRIES)
 * @e: the entries, pointing into @body
 * @wfek: version 4: the wrapped file key (REFS_EFS_V4_WFEK_LEN bytes)
 * @wiv: version 4: the wrapped IV start values (REFS_EFS_V4_WIV_LEN)
 * @body: a copy of the $EFS body (owned)
 * @len: its length
 */
struct refs_efs {
	u32 version;
	u32 n;
	struct refs_efs_entry e[REFS_EFS_MAX_ENTRIES];
	const u8 *wfek;
	const u8 *wiv;
	u8 *body;
	u32 len;
};

/**
 * struct refs_efs_ops - a decryptor, provided by userspace (spec 017 T003)
 * @open: find an entry of @efs that the caller's key opens and unwrap the
 *	file key into *@fkey. Return: 0, -EACCES when no entry matches the
 *	key, -EOPNOTSUPP when only an entry of a form outside the facts
 *	matches (a key or cipher not verified), -REFS_EFSCORRUPTED when a
 *	matching entry does not unwrap to a valid key block, or -ENOMEM.
 * @decrypt: decrypt @len bytes in place, whole REFS_EFS_UNIT units, the
 *	first at byte @off of the file (F-FEAT-045). Return: 0 or a negative
 *	errno.
 * @close: wipe and release a file key from @open
 * @priv: the caller's state
 *
 * The kernel never sets one: there encrypted files stay refused.
 */
struct refs_efs_ops {
	int (*open)(const struct refs_efs_ops *ops, const struct refs_efs *efs,
		    void **fkey);
	int (*decrypt)(const struct refs_efs_ops *ops, void *fkey, u64 off,
		       u8 *buf, u32 len);
	void (*close)(const struct refs_efs_ops *ops, void *fkey);
	void *priv;
};

int refs_efs_parse(const u8 *val, u32 len, struct refs_efs *efs);
void refs_efs_free(struct refs_efs *efs);
int refs_efs_fek_parse(const u8 *blob, u32 len, const u8 **key);
int refs_efs_master_parse(const u8 *blob, u32 len, const u8 **key);
int refs_efs_read_rec(struct refs_volume *vol, const struct refs_recval *rv,
		      struct refs_efs *efs);
bool refs_efs_is_attr(const struct refs_attr *a);

#endif /* REFS_EFS_H */
