// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_efs_key.c - EFS decryption with the user's own key, through
 * OpenSSL (spec 017 T005).
 *
 * - The key: a PKCS#12 file with the user's certificate and RSA key; the
 *   password from a file, a descriptor or the terminal (clarification 2).
 * - Matching (F-FEAT-043, F-FEAT-066): any entry of the DDF or DRF list
 *   whose thumbprint equals the SHA-1 of the certificate (a user or a
 *   recovery agent).
 * - The file key, version 2 (F-FEAT-044): the wrapped key byte-reversed,
 *   RSA-decrypted with PKCS#1 v1.5, then checked as a file key block
 *   (refs_efs_fek_parse()); the IV start values are the constants of
 *   F-FEAT-045.
 * - Version 4 (F-FEAT-068), RSA protectors: the same RSA step gives the
 *   master key block (refs_efs_master_parse()); the file key and the IV
 *   start values are unwrapped from the file key info with AES key wrap
 *   (RFC 3394) under the master key. ECC protectors are refused.
 * - The data (F-FEAT-045): AES-256-CBC per 512-byte unit, the IV from the
 *   two start values plus the unit's offset.
 *
 * Key hygiene (FR-004): the private key stays in OpenSSL; the password,
 * the reversed wrapped key and the unwrapped file key block live in
 * OpenSSL's secure heap where it can be set up and are wiped before
 * release; the AES key schedule lives in OpenSSL's cipher context, which
 * OpenSSL wipes when it is freed; a process that loads a key is made
 * non-dumpable (no core dump, no ptrace by other users); nothing about a
 * key is ever logged, only the file and the reason.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/prctl.h>
#include <sys/resource.h>

#include <openssl/crypto.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/pkcs12.h>
#include <openssl/rsa.h>
#include <openssl/x509.h>

#include "refs_user.h"
#include "refs_util.h"
#include "refs_le.h"
#include "refs_efs_key.h"

#define PASS_MAX	1024
#define IV_LO		0x5816657BE9161312ULL	/* F-FEAT-045 */
#define IV_HI		0x1989ADBE44918961ULL
#define SECURE_HEAP	(1024 * 1024)	/* the RSA key and short-lived buffers */

struct refs_efs_key {
	struct refs_efs_ops ops;
	EVP_PKEY *pkey;
	u8 thumb[REFS_EFS_THUMB_LEN];
};

/*
 * One open file's key: its AES context and IV start values (normal
 * memory: one per open file)
 */
struct efs_fkey {
	EVP_CIPHER_CTX *ctx;
	u64 iv0, iv1;
};

static void put_le64(u8 *p, u64 v)
{
	int i;

	for (i = 0; i < 8; i++)
		p[i] = v >> (8 * i);
}

/**
 * refs_efs_iv() - the IV of the unit at byte @off of a file (F-FEAT-045)
 * @off: the unit's byte offset (a multiple of 512)
 * @iv: result: two little-endian u64, each a constant plus @off (mod 2^64)
 */
void refs_efs_iv(u64 off, u8 iv[16])
{
	refs_efs_iv_from(IV_LO, IV_HI, off, iv);
}

/**
 * refs_efs_iv_from() - the IV of the unit at byte @off from two start
 *	values (F-FEAT-045; version 4 takes them from the file, F-FEAT-068)
 * @iv0: first start value
 * @iv1: second start value
 * @off: the unit's byte offset
 * @iv: result: each start value plus @off (mod 2^64), little-endian
 */
void refs_efs_iv_from(u64 iv0, u64 iv1, u64 off, u8 iv[16])
{
	put_le64(iv, iv0 + off);
	put_le64(iv + 8, iv1 + off);
}

static int efs_decrypt(const struct refs_efs_ops *ops, void *fkey, u64 off,
		       u8 *buf, u32 len)
{
	struct efs_fkey *f = fkey;
	u8 iv[16];
	u32 i;
	int n;

	if (len % REFS_EFS_UNIT || off % REFS_EFS_UNIT)
		return -EINVAL;
	/* in place: whole blocks, no padding, a fresh IV per unit */
	for (i = 0; i < len; i += REFS_EFS_UNIT) {
		refs_efs_iv_from(f->iv0, f->iv1, off + i, iv);
		if (!EVP_DecryptInit_ex(f->ctx, NULL, NULL, NULL, iv) ||
		    !EVP_DecryptUpdate(f->ctx, buf + i, &n, buf + i,
				       REFS_EFS_UNIT) ||
		    n != REFS_EFS_UNIT) {
			ERR_clear_error();
			return -EIO;
		}
	}
	return 0;
}

static void efs_close(const struct refs_efs_ops *ops, void *fkey)
{
	struct efs_fkey *f = fkey;

	if (!f)
		return;
	EVP_CIPHER_CTX_free(f->ctx);	/* wipes the expanded key */
	free(f);
}

/* RSA PKCS#1 v1.5 on the byte-reversed wrapped key (F-FEAT-044) */
static int unwrap(struct refs_efs_key *k, const struct refs_efs_entry *e,
		  u8 *blob, size_t *blen)
{
	EVP_PKEY_CTX *ctx;
	u8 *rev;
	u32 i;
	int ret = -REFS_EFSCORRUPTED;

	if ((u32)EVP_PKEY_get_size(k->pkey) != e->wrapped_len)
		return -REFS_EFSCORRUPTED;
	rev = OPENSSL_secure_malloc(e->wrapped_len);
	ctx = EVP_PKEY_CTX_new(k->pkey, NULL);
	if (!rev || !ctx) {
		ret = -ENOMEM;
		goto out;
	}
	for (i = 0; i < e->wrapped_len; i++)
		rev[i] = e->wrapped[e->wrapped_len - 1 - i];
	if (EVP_PKEY_decrypt_init(ctx) <= 0 ||
	    EVP_PKEY_CTX_set_rsa_padding(ctx, RSA_PKCS1_PADDING) <= 0)
		goto out;
	/*
	 * A padding error is not an oracle here (the user decrypts their own
	 * files); explicit rejection where the library offers the choice.
	 * The block is checked either way.
	 */
	EVP_PKEY_CTX_ctrl_str(ctx, "rsa_pkcs1_implicit_rejection", "0");
	if (EVP_PKEY_decrypt(ctx, blob, blen, rev, e->wrapped_len) > 0)
		ret = 0;
out:
	ERR_clear_error();
	EVP_PKEY_CTX_free(ctx);
	if (rev)
		OPENSSL_secure_clear_free(rev, e->wrapped_len);
	return ret;
}

/* RFC 3394 AES key unwrap of @in (@len bytes) under a 256-bit @kek */
static int aes_unwrap(const u8 *kek, const u8 *in, u32 len, u8 *out)
{
	EVP_CIPHER_CTX *ctx = EVP_CIPHER_CTX_new();
	int n = 0, m = 0, ret = -REFS_EFSCORRUPTED;

	if (!ctx)
		return -ENOMEM;
	EVP_CIPHER_CTX_set_flags(ctx, EVP_CIPHER_CTX_FLAG_WRAP_ALLOW);
	if (EVP_DecryptInit_ex(ctx, EVP_aes_256_wrap(), NULL, kek, NULL) &&
	    EVP_DecryptUpdate(ctx, out, &n, in, len) &&
	    EVP_DecryptFinal_ex(ctx, out + n, &m) && n + m == (int)len - 8)
		ret = 0;
	EVP_CIPHER_CTX_free(ctx);
	ERR_clear_error();
	return ret;
}

/*
 * The AES key and IV start values of one entry: version 2 from the file
 * key block, version 4 through the master key. @keybuf holds 32 + 16
 * bytes of secure memory.
 */
static int entry_key(struct refs_efs_key *k, const struct refs_efs *efs,
		     const struct refs_efs_entry *e, u8 *blob, u8 *keybuf,
		     u64 *iv0, u64 *iv1)
{
	size_t blen = REFS_EFS_KEY_MAX;
	const u8 *key;
	int ret;

	ret = unwrap(k, e, blob, &blen);
	if (ret)
		return ret;
	if (e->prot == REFS_EFS_PROT_FEK) {
		ret = refs_efs_fek_parse(blob, blen, &key);
		if (ret)
			return ret;
		memcpy(keybuf, key, REFS_EFS_AES_KEY);
		*iv0 = IV_LO;
		*iv1 = IV_HI;
		return 0;
	}
	ret = refs_efs_master_parse(blob, blen, &key);
	if (!ret)
		ret = aes_unwrap(key, efs->wfek, REFS_EFS_V4_WFEK_LEN, keybuf);
	if (!ret)
		ret = aes_unwrap(key, efs->wiv, REFS_EFS_V4_WIV_LEN,
				 keybuf + REFS_EFS_AES_KEY);
	if (ret)
		return ret;
	*iv0 = refs_le64(keybuf + REFS_EFS_AES_KEY);
	*iv1 = refs_le64(keybuf + REFS_EFS_AES_KEY + 8);
	return 0;
}

static int efs_open(const struct refs_efs_ops *ops, const struct refs_efs *efs,
		    void **fkey)
{
	struct refs_efs_key *k = ops->priv;
	struct efs_fkey *f = NULL;
	u8 *blob, *keybuf;
	u64 iv0 = 0, iv1 = 0;
	int ret = -EACCES, r;
	u32 i;

	*fkey = NULL;
	blob = OPENSSL_secure_malloc(REFS_EFS_KEY_MAX);
	keybuf = OPENSSL_secure_malloc(REFS_EFS_AES_KEY + 16);
	if (!blob || !keybuf) {
		ret = -ENOMEM;
		goto out;
	}
	/* every entry of both lists, in no fixed order (F-FEAT-066) */
	for (i = 0; i < efs->n; i++) {
		const struct refs_efs_entry *e = &efs->e[i];

		if (memcmp(e->thumb, k->thumb, REFS_EFS_THUMB_LEN))
			continue;
		if (e->prot == REFS_EFS_PROT_UNSUP) {	/* ECC: F-FEAT-068 */
			if (ret == -EACCES)
				ret = -EOPNOTSUPP;
			continue;
		}
		r = entry_key(k, efs, e, blob, keybuf, &iv0, &iv1);
		if (!r) {
			ret = 0;
			break;
		}
		if (r != -EOPNOTSUPP || ret == -EACCES)
			ret = r;
	}
	if (!ret) {
		f = calloc(1, sizeof(*f));
		if (f)
			f->ctx = EVP_CIPHER_CTX_new();
		if (!f || !f->ctx)
			ret = -ENOMEM;
	}
	if (!ret && (!EVP_DecryptInit_ex(f->ctx, EVP_aes_256_cbc(), NULL,
					 keybuf, NULL) ||
		     !EVP_CIPHER_CTX_set_padding(f->ctx, 0)))
		ret = -EIO;
	if (!ret) {
		f->iv0 = iv0;
		f->iv1 = iv1;
	}
out:
	if (blob)
		OPENSSL_secure_clear_free(blob, REFS_EFS_KEY_MAX);
	if (keybuf)
		OPENSSL_secure_clear_free(keybuf, REFS_EFS_AES_KEY + 16);
	ERR_clear_error();
	if (ret) {
		efs_close(ops, f);
		return ret;
	}
	*fkey = f;
	return 0;
}

/* The password's first line from @fd; wiped by the caller */
static int read_pass_fd(int fd, char *buf, size_t size)
{
	size_t n = 0;
	ssize_t got;

	while (n < size - 1) {
		got = read(fd, buf + n, size - 1 - n);
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0)
			return -errno;
		if (!got)
			break;
		n += got;
		if (memchr(buf, '\n', n))
			break;
	}
	buf[n] = 0;
	buf[strcspn(buf, "\r\n")] = 0;
	return 0;
}

static int get_pass(const struct refs_efs_pass *pass, const char *pfx,
		    char *buf, size_t size, char *err, size_t errlen)
{
	char prompt[256];
	int fd, ret;

	if (pass && pass->file) {
		fd = open(pass->file, O_RDONLY | O_CLOEXEC);
		if (fd < 0) {
			ret = -errno;
			snprintf(err, errlen, "%s: %s", pass->file,
				 strerror(-ret));
			return ret;
		}
		ret = read_pass_fd(fd, buf, size);
		close(fd);
	} else if (pass && pass->fd >= 0) {
		ret = read_pass_fd(pass->fd, buf, size);
	} else {
		snprintf(prompt, sizeof(prompt), "Password for %s: ", pfx);
		ret = EVP_read_pw_string(buf, size, prompt, 0) ? -EIO : 0;
	}
	if (ret)
		snprintf(err, errlen, "the PFX password could not be read");
	return ret;
}

static int load_pfx(struct refs_efs_key *k, const char *pfx, const char *pw,
		    char *err, size_t errlen)
{
	X509 *cert = NULL;
	PKCS12 *p12 = NULL;
	unsigned int n = 0;
	BIO *bio;
	int ret = -EINVAL;

	bio = BIO_new_file(pfx, "rb");
	if (!bio) {
		snprintf(err, errlen, "%s: cannot be read", pfx);
		return -ENOENT;
	}
	p12 = d2i_PKCS12_bio(bio, NULL);
	BIO_free(bio);
	if (!p12) {
		snprintf(err, errlen, "%s: not a PKCS#12 (PFX) file", pfx);
		goto out;
	}
	if (!PKCS12_parse(p12, pw, &k->pkey, &cert, NULL)) {
		snprintf(err, errlen, "%s: wrong password, or a PFX this build cannot read",
			 pfx);
		ret = -EACCES;
		goto out;
	}
	if (!k->pkey || !cert) {
		snprintf(err, errlen, "%s: holds no certificate with its private key",
			 pfx);
		goto out;
	}
	if (EVP_PKEY_get_base_id(k->pkey) != EVP_PKEY_RSA) {
		snprintf(err, errlen, "%s: not an RSA key (other key types are not supported)",
			 pfx);
		ret = -EOPNOTSUPP;
		goto out;
	}
	if (!X509_digest(cert, EVP_sha1(), k->thumb, &n) ||
	    n != REFS_EFS_THUMB_LEN) {
		snprintf(err, errlen, "%s: certificate thumbprint failed", pfx);
		goto out;
	}
	ret = 0;
out:
	X509_free(cert);
	PKCS12_free(p12);
	ERR_clear_error();
	return ret;
}

/**
 * refs_efs_key_load() - load the user's key from a PFX file
 * @pfx: the PKCS#12 file
 * @pass: where the password comes from (NULL: the terminal)
 * @out: the key; release with refs_efs_key_free()
 * @err: a message for the user on failure (never key material)
 * @errlen: its size
 *
 * Return: 0 or a negative errno.
 */
int refs_efs_key_load(const char *pfx, const struct refs_efs_pass *pass,
		      struct refs_efs_key **out, char *err, size_t errlen)
{
	struct refs_efs_key *k;
	char *pw;
	int ret;

	*out = NULL;
	*err = 0;
	/* no core dump and no ptrace by others while keys are in memory */
	prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
	setrlimit(RLIMIT_CORE, &(struct rlimit){ 0, 0 });
	/* the secure heap, where the system allows it (else plain memory) */
	if (!CRYPTO_secure_malloc_initialized())
		CRYPTO_secure_malloc_init(SECURE_HEAP, 64);
	pw = OPENSSL_secure_zalloc(PASS_MAX);
	k = calloc(1, sizeof(*k));
	if (!pw || !k) {
		OPENSSL_secure_clear_free(pw, PASS_MAX);
		free(k);
		snprintf(err, errlen, "out of memory");
		return -ENOMEM;
	}
	ret = get_pass(pass, pfx, pw, PASS_MAX, err, errlen);
	if (!ret)
		ret = load_pfx(k, pfx, pw, err, errlen);
	OPENSSL_secure_clear_free(pw, PASS_MAX);
	if (ret) {
		refs_efs_key_free(k);
		return ret;
	}
	k->ops.open = efs_open;
	k->ops.decrypt = efs_decrypt;
	k->ops.close = efs_close;
	k->ops.priv = k;
	*out = k;
	return 0;
}

/**
 * refs_efs_key_free() - release a key from refs_efs_key_load()
 * @k: the key, or NULL
 */
void refs_efs_key_free(struct refs_efs_key *k)
{
	if (!k)
		return;
	EVP_PKEY_free(k->pkey);
	OPENSSL_cleanse(k, sizeof(*k));
	free(k);
}

/**
 * refs_efs_key_ops() - the decryptor to set as the volume's @efs
 * @k: a loaded key; must outlive every stream opened with it
 *
 * Return: the operations.
 */
const struct refs_efs_ops *refs_efs_key_ops(struct refs_efs_key *k)
{
	return &k->ops;
}
