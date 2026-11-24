/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_compress.h - reading compressed containers (spec 013;
 * docs/format/features.md F-FEAT-034 to F-FEAT-037, F-FEAT-048,
 * containers.md F-CONT-013, F-CONT-016).
 */
#ifndef REFS_COMPRESS_H
#define REFS_COMPRESS_H

#include "refs_env.h"

struct refs_volume;

/*
 * Cases the facts do not verify yet (spec 013 clarification 4, design
 * goals clarification 13). Each is written and tested on builder volumes
 * and refused per file on real volumes until its RE question is answered;
 * release 1.1 needs every one of them on.
 *
 * Each sets one bit of refs_volume.cz_allow at open; tests turn the bits
 * on per volume (REFS_CZ_ALLOW_*).
 *
 * REFS_CZ_MULTIRANGE_VERIFIED: compacted containers of 3 or 4 ranges
 *	(F-CONT-013: D; one and two ranges are verified, EXP-097, and read).
 * REFS_CZ_V39_VERIFIED: compressed volumes of 3.9 and 3.11 (F-FEAT-052:
 *	verified on EXP-104 and EXP-105, as 3.8, 3.10, 3.12 and 3.13 on
 *	EXP-102, EXP-103, EXP-091 and EXP-092): on.
 * REFS_CZ_FORMAT3_VERIFIED: format 3, LZ4 with QAT, decoded as LZ4
 *	(F-FEAT-053, D-high; the lab cannot write it).
 * REFS_CZ_CSUM64_VERIFIED: unit checksum type 2, CRC-64 (F-FEAT-053:
 *	verified on EXP-101, 64 KiB clusters): on.
 */
#define REFS_CZ_MULTIRANGE_VERIFIED	false
#define REFS_CZ_V39_VERIFIED		true
#define REFS_CZ_FORMAT3_VERIFIED	false
#define REFS_CZ_CSUM64_VERIFIED		true

#define REFS_CZ_ALLOW_MULTIRANGE	0x1
#define REFS_CZ_ALLOW_V39		0x2
#define REFS_CZ_ALLOW_FORMAT3		0x4
#define REFS_CZ_ALLOW_CSUM64		0x8
/*
 * The forms a user may turn on with an option, on driver facts only
 * (constitution Principle V, 1.0.3): none at present. CRC-64 units were
 * the first (owner 2026-11-23) until EXP-101 verified them; the option
 * went with that (owner).
 */
#define REFS_CZ_ALLOW_OPTIN		0
/* The bits of the verified cases (refs_volume_open()) */
#define REFS_CZ_ALLOW_DEFAULT						\
	((REFS_CZ_MULTIRANGE_VERIFIED ? REFS_CZ_ALLOW_MULTIRANGE : 0) |	\
	 (REFS_CZ_V39_VERIFIED ? REFS_CZ_ALLOW_V39 : 0) |		\
	 (REFS_CZ_FORMAT3_VERIFIED ? REFS_CZ_ALLOW_FORMAT3 : 0) |	\
	 (REFS_CZ_CSUM64_VERIFIED ? REFS_CZ_ALLOW_CSUM64 : 0))

/* Decoded units kept per volume (spec 013 plan "a few units, LRU") */
#define REFS_CZ_SLOTS			4
/* Largest unit size accepted, in bytes */
#define REFS_CZ_MAX_UNIT		0x100000

struct refs_cz;

int refs_cz_unverified(const char *name, unsigned int *bits);
int refs_cz_check(struct refs_volume *vol, u32 ci);
int refs_cz_read(struct refs_volume *vol, u32 ci, u64 off, u32 skip,
		 u8 *out, u64 len);
void refs_cz_free(struct refs_volume *vol);

#endif /* REFS_COMPRESS_H */
