/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_crc.h - the two checksums of ReFS metadata: CRC-32C (type 1,
 * F-CSUM-009) and CRC-64/NVME (type 2, F-CSUM-010).
 *
 * The *_update() functions come from the environment (refs_shim.h): the
 * kernel uses its CRC library, userspace and kernels without CONFIG_CRC64
 * use the table code in refs_crc.c. They work on the raw register (no
 * inversion), so a checksum can be computed in pieces; refs_crc32c() and
 * refs_crc64_nvme() apply the initial value and final XOR of both
 * algorithms (all ones).
 */
#ifndef REFS_CRC_H
#define REFS_CRC_H

#include "refs_shim.h"

u32 refs_crc32c_generic(u32 crc, const void *p, size_t len);
u64 refs_crc64_generic(u64 crc, const void *p, size_t len);

/**
 * refs_crc32c() - CRC-32C of a buffer
 * @p: data
 * @len: length in bytes
 *
 * Return: the finished CRC-32C (F-CSUM-009).
 */
static inline u32 refs_crc32c(const void *p, size_t len)
{
	return ~refs_crc32c_update(~0U, p, len);
}

/**
 * refs_crc64_nvme() - CRC-64/NVME of a buffer
 * @p: data
 * @len: length in bytes
 *
 * Return: the finished CRC-64/NVME (F-CSUM-010).
 */
static inline u64 refs_crc64_nvme(const void *p, size_t len)
{
	return ~refs_crc64_update(~0ULL, p, len);
}

#endif /* REFS_CRC_H */
