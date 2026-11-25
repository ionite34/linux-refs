/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_efs_key.h - EFS decryption with the user's own key, through
 * OpenSSL (spec 017 T005; F-FEAT-043 to F-FEAT-046). Userspace only; built
 * when libcrypto is found (REFS_HAVE_EFS).
 */
#ifndef REFS_EFS_KEY_H
#define REFS_EFS_KEY_H

#include <stddef.h>
#include "refs_efs.h"

struct refs_efs_key;

/**
 * struct refs_efs_pass - where the PFX password comes from (clarification
 *	2: never an argument, never the environment)
 * @file: a file whose first line is the password, or NULL
 * @fd: a descriptor to read it from, or -1
 *
 * With neither, it is asked on the terminal without echo.
 */
struct refs_efs_pass {
	const char *file;
	int fd;
};

int refs_efs_key_load(const char *pfx, const struct refs_efs_pass *pass,
		      struct refs_efs_key **out, char *err, size_t errlen);
void refs_efs_key_free(struct refs_efs_key *k);
const struct refs_efs_ops *refs_efs_key_ops(struct refs_efs_key *k);
void refs_efs_iv(u64 off, u8 iv[16]);
void refs_efs_iv_from(u64 iv0, u64 iv1, u64 off, u8 iv[16]);

#endif /* REFS_EFS_KEY_H */
