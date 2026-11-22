/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_util.h - small helpers every parser of the shared core uses: range
 * checks for offsets and lengths taken from disk, and the error codes for
 * damaged metadata.
 */
#ifndef REFS_UTIL_H
#define REFS_UTIL_H

#include "refs_env.h"

/*
 * Error codes for damaged metadata, used as negative values like any errno
 * (the same convention as other Linux filesystems): a structure that breaks
 * a format rule or a bound, and a checksum mismatch.
 */
#define REFS_EFSCORRUPTED EUCLEAN
#define REFS_EFSBADCRC EBADMSG

/**
 * refs_in_bounds() - check that a range lies inside an area
 * @size: size of the area in bytes
 * @off: start of the range, relative to the area
 * @len: length of the range in bytes (0 is allowed)
 *
 * Every offset and length read from disk goes through this check before it
 * is used. The sum is checked for overflow.
 *
 * Return: true when [@off, @off + @len) lies inside [0, @size).
 */
static inline bool refs_in_bounds(u64 size, u64 off, u64 len)
{
	u64 end;

	if (check_add_overflow(off, len, &end))
		return false;
	return end <= size;
}

/*
 * Fuzz builds only (-DREFS_FUZZING, never in the kernel or the tools):
 * checksums are still computed but a mismatch does not reject, so the
 * fuzzer reaches the structures behind them. The checksum code itself is
 * covered by the unit tests. Without the define this is just @ok.
 */
#ifdef REFS_FUZZING
#define refs_csum_ok(ok) ((void)(ok), true)
#else
#define refs_csum_ok(ok) (ok)
#endif

#endif /* REFS_UTIL_H */
