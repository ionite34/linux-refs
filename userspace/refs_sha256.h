/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_sha256.h - SHA-256 (FIPS 180-4) for the tools and the lab tests
 * (spec 005 T012). Userspace only.
 */
#ifndef REFS_SHA256_H
#define REFS_SHA256_H

#include <stddef.h>
#include "refs_env.h"

struct refs_sha256 {
	u32 h[8];
	u64 bytes;
	u8 buf[64];
	size_t n;
};

void refs_sha256_init(struct refs_sha256 *c);
void refs_sha256_update(struct refs_sha256 *c, const void *data, size_t len);
void refs_sha256_final(struct refs_sha256 *c, u8 out[32]);
void refs_sha256_hex(const u8 dig[32], char out[65]);

#endif /* REFS_SHA256_H */
