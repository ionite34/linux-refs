/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_le.h - little-endian loads from byte pointers.
 *
 * All on-disk integers are little-endian. These helpers read them byte by
 * byte, so they work for any alignment and any host byte order. Callers must
 * have checked that the bytes are inside their buffer.
 */
#ifndef REFS_LE_H
#define REFS_LE_H

#include "refs_env.h"

/**
 * refs_le16() - load a little-endian 16-bit value
 * @p: pointer to at least 2 readable bytes
 *
 * Return: the value in host byte order.
 */
static inline u16 refs_le16(const u8 *p)
{
	return (u16)p[0] | (u16)p[1] << 8;
}

/**
 * refs_le32() - load a little-endian 32-bit value
 * @p: pointer to at least 4 readable bytes
 *
 * Return: the value in host byte order.
 */
static inline u32 refs_le32(const u8 *p)
{
	return (u32)p[0] | (u32)p[1] << 8 | (u32)p[2] << 16 | (u32)p[3] << 24;
}

/**
 * refs_le64() - load a little-endian 64-bit value
 * @p: pointer to at least 8 readable bytes
 *
 * Return: the value in host byte order.
 */
static inline u64 refs_le64(const u8 *p)
{
	return (u64)refs_le32(p) | (u64)refs_le32(p + 4) << 32;
}

#endif /* REFS_LE_H */
