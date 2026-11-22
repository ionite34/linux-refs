/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_ref.h - page references and the checks of the checksums they carry
 * (docs/format/checksums.md).
 */
#ifndef REFS_REF_H
#define REFS_REF_H

#include "refs_format.h"
#include "refs_shim.h"

/**
 * struct refs_pageref - a parsed page reference (F-CSUM-001)
 * @lcn: the clusters that hold the page, in order (F-CSUM-002); slots after
 *	the page's cluster count are zero
 * @csum_type: REFS_CSUM_CRC32C or REFS_CSUM_CRC64 (F-CSUM-004)
 * @digest_len: 4 for CRC-32C, 8 for CRC-64 (F-CSUM-006)
 * @digest: the expected checksum (F-CSUM-007)
 */
struct refs_pageref {
	u64 lcn[REFS_REF_LCNS];
	u8 csum_type;
	u8 digest_len;
	u64 digest;
};

int refs_pageref_parse(const u8 *p, size_t avail, size_t ref_size,
		       unsigned int nlcns, struct refs_pageref *ref);
int refs_pageref_verify(const struct refs_pageref *ref, const void *data,
			size_t len);
int refs_self_csum_verify(const u8 *block, size_t len, u32 ref_off,
			  u32 ref_len, const struct refs_pageref *ref);

#endif /* REFS_REF_H */
