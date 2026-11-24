/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_pcache.h - an optional cache of verified metadata pages (spec 012
 * T005). refs_page_read() asks it before reading a page and offers it
 * every page it has read and verified. A cached page is reused only for
 * the same real locations, the same expected checksum and the same table:
 * two references to one location with different checksums never share a
 * page, so a reference whose checksum does not match the data on disk
 * still fails. The parse runs on every read, cached or not. Without a
 * cache everything is as in release 1.0.
 */
#ifndef REFS_PCACHE_H
#define REFS_PCACHE_H

#include "refs_env.h"
#include "refs_format.h"

/**
 * struct refs_pcache_key - what a cached page must match
 * @lcn: its real LCNs (after translation), unused ones 0
 * @digest: the checksum the reference expects
 * @table_id: the table the page belongs to
 * @size: the page size
 * @csum_type: the reference's checksum type
 */
struct refs_pcache_key {
	u64 lcn[REFS_REF_LCNS];
	u64 digest;
	u64 table_id;
	u32 size;
	u8 csum_type;
};

/**
 * struct refs_pcache_ops - a cache implementation (one per environment)
 * @create: a cache for one volume of at most @bytes, or NULL (then the
 *	volume runs without one)
 * @destroy: free it; every reference must have been released
 * @get: the page matching @k, read-only, or NULL on a miss; on a hit
 *	*@ref is set and the page stays valid until @release (spec 012
 *	T008: no copy)
 * @put: hand the verified page @buf (from refs_alloc(), @k->size bytes)
 *	to the cache: 0 and *@ref set when it keeps it (it owns @buf from
 *	then on, valid until @release); nonzero when it does not (a page of
 *	that key is already kept, or no room): @buf stays the caller's
 * @release: drop a reference from @get or @put
 *
 * A page leaving the cache (LRU, memory pressure) is freed only when its
 * last reference is released.
 */
struct refs_pcache_ops {
	void *(*create)(u64 bytes);
	void (*destroy)(void *c);
	const void *(*get)(void *c, const struct refs_pcache_key *k,
			   void **ref);
	int (*put)(void *c, const struct refs_pcache_key *k, void *buf,
		   void **ref);
	void (*release)(void *c, void *ref);
};

/* Default size of a volume's cache (spec 012 plan) */
#define REFS_PCACHE_DEFAULT_MB	64

#endif /* REFS_PCACHE_H */
