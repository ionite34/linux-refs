// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_codec.c - the userspace codecs for compressed data (spec 013 T005):
 * liblz4 and libzstd, each optional (REFS_HAVE_LZ4, REFS_HAVE_ZSTD from
 * pkg-config in userspace/Makefile). No decoder of our own.
 */
#include <stdint.h>

#ifdef REFS_HAVE_LZ4
#include <lz4.h>
#endif
#ifdef REFS_HAVE_ZSTD
#include <zstd.h>
#endif

#include "refs_user.h"

#if !defined(REFS_HAVE_LZ4) || !defined(REFS_HAVE_ZSTD)
/* A library this build lacks: the per-file refusal names the package */
static int no_codec(const char *name, const char *pkg)
{
	refs_log_ratelimited(REFS_LOG_ERR,
			     "compressed data in %s format: built without %s; file refused",
			     name, pkg);
	return -EOPNOTSUPP;
}
#endif

/**
 * refs_decompress() - decode one compression unit (see refs_shim.h):
 * liblz4 and libzstd, each optional (spec 013 clarification 1)
 * @ctx: codec context (a ZSTD_DCtx)
 * @format: 1 LZ4 block, 2 ZSTD frame
 * @src: stored bytes
 * @slen: their length
 * @dst: destination
 * @dlen: exact uncompressed length
 *
 * Return: 0, -EOPNOTSUPP, -ENOMEM or -EINVAL.
 */
int refs_decompress(void **ctx, u16 format, const void *src, u32 slen,
		    void *dst, u32 dlen)
{
	if (slen > INT32_MAX || dlen > INT32_MAX)
		return -EINVAL;
	switch (format) {
	case 1:
#ifdef REFS_HAVE_LZ4
		(void)ctx;
		return LZ4_decompress_safe(src, dst, (int)slen, (int)dlen) ==
		       (int)dlen ? 0 : -EINVAL;
#else
		return no_codec("LZ4", "liblz4");
#endif
	case 2:
#ifdef REFS_HAVE_ZSTD
	{
		size_t got;

		if (!*ctx) {
			*ctx = ZSTD_createDCtx();
			if (!*ctx)
				return -ENOMEM;
		}
		/* exactly one frame (F-FEAT-048), all of @src */
		got = ZSTD_findFrameCompressedSize(src, slen);
		if (ZSTD_isError(got) || got != slen)
			return -EINVAL;
		got = ZSTD_decompressDCtx(*ctx, dst, dlen, src, slen);
		return !ZSTD_isError(got) && got == dlen ? 0 : -EINVAL;
	}
#else
		return no_codec("ZSTD", "libzstd");
#endif
	default:
		return -EINVAL;
	}
}

/**
 * refs_decompress_free() - free a codec context
 * @ctx: the context, or NULL
 */
void refs_decompress_free(void *ctx)
{
#ifdef REFS_HAVE_ZSTD
	ZSTD_freeDCtx(ctx);
#else
	(void)ctx;
#endif
}
