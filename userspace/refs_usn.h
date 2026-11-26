/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_usn.h - change journal (USN) records (release 1.5 F4, spec 027).
 * The record layouts are Microsoft's public ones (USN_RECORD_V2,
 * USN_RECORD_V3, the header of USN_RECORD_V4; the USN_REASON_* flags, from
 * the Windows SDK documentation); where ReFS keeps the journal comes from
 * the RE track (F-USN-001 to F-USN-006). Userspace only.
 */
#ifndef REFS_USN_H
#define REFS_USN_H

#include "refs_shim.h"

/**
 * struct refs_usn_rec - one change journal record
 * @len: its length in bytes (RecordLength)
 * @major: format version 2, 3 or 4
 * @minor: minor version
 * @file: file reference, 16 bytes (a V2 64-bit one in the first 8)
 * @parent: parent reference, as @file
 * @usn: its USN (its offset in the journal stream)
 * @time: FILETIME (V2, V3)
 * @reason: USN_REASON_* flags
 * @source: SourceInfo
 * @attributes: FileAttributes (V2, V3)
 * @name: the name, UTF-16LE (V2, V3), NULL for V4
 * @name_units: its length in code units
 */
struct refs_usn_rec {
	u32 len;
	u16 major;
	u16 minor;
	u8 file[16];
	u8 parent[16];
	u64 usn;
	u64 time;
	u32 reason;
	u32 source;
	u32 attributes;
	const u8 *name;
	u16 name_units;
};

/**
 * struct refs_usn_seg - a stretch of the journal stream that holds records
 * @off: its first stream offset
 * @stop: the offset after it
 * @delta: the USN at a stream offset is the offset plus this (mod 2^64)
 */
struct refs_usn_seg {
	u64 off;
	u64 stop;
	u64 delta;
};

typedef int (*refs_usn_fn)(void *ctx, const struct refs_usn_rec *r);

int refs_usn_parse(const u8 *buf, size_t avail, struct refs_usn_rec *r);
int refs_usn_iter(const u8 *buf, size_t len, u64 base, u64 end,
		  refs_usn_fn fn, void *ctx, u64 *next);
int refs_usn_segments(const u64 state[4], u64 size,
		      struct refs_usn_seg seg[2], u32 *nseg);
size_t refs_usn_reasons(u32 reason, char *out, size_t size);

#endif /* REFS_USN_H */
