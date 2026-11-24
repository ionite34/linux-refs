// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_kpcache.c - the kernel's verified-page cache (spec 012 T007, plan
 * changed 2026-11-23): whole verified metadata pages in a bounded LRU per
 * volume, matched on the whole key of refs_pcache.h (real locations,
 * expected checksum, table, size), with a shrinker so the kernel reclaims
 * it under memory pressure. The core calls get and put under the volume
 * lock; the shrinker runs from reclaim, so the cache has its own spinlock
 * and allocates and frees outside it. Pages are shared by reference (spec
 * 012 T008): an entry taken out of the cache while referenced is freed
 * by its last release.
 */
#include <linux/hash.h>
#include <linux/list.h>
#include <linux/mm.h>
#include <linux/shrinker.h>
#include <linux/slab.h>
#include <linux/spinlock.h>

#include "refs_kernel.h"
#include "refs_pcache.h"

#define KPC_BITS	10

struct kpc_ent {
	struct hlist_node hash;
	struct list_head lru;
	struct refs_pcache_key k;
	unsigned int refs;	/* references handed out */
	bool gone;		/* out of the cache, freed by the last release */
	u8 *data;		/* the page, owned by the entry */
};

struct kpc {
	spinlock_t lock;	/* everything below; the shrinker runs in reclaim */
	u64 max;
	u64 used;
	unsigned long nr;
	struct list_head lru;	/* newest first */
	struct hlist_head b[1 << KPC_BITS];
	struct shrinker *shrinker;
};

static u32 kpc_bucket(const struct refs_pcache_key *k)
{
	return hash_64(k->lcn[0] ^ k->digest ^ (k->table_id << 17),
		       KPC_BITS);
}

static bool kpc_same(const struct refs_pcache_key *a,
		     const struct refs_pcache_key *b)
{
	return !memcmp(a->lcn, b->lcn, sizeof(a->lcn)) &&
	       a->digest == b->digest && a->table_id == b->table_id &&
	       a->size == b->size && a->csum_type == b->csum_type;
}

static struct kpc_ent *kpc_find(struct kpc *c, const struct refs_pcache_key *k)
{
	struct kpc_ent *e;

	hlist_for_each_entry(e, &c->b[kpc_bucket(k)], hash)
		if (kpc_same(&e->k, k))
			return e;
	return NULL;
}

/*
 * Take the oldest entry out of the cache; lock held. Unreferenced: onto
 * @out to be freed after unlocking; referenced: marked gone, freed by its
 * last release.
 */
static void kpc_evict_one(struct kpc *c, struct list_head *out)
{
	struct kpc_ent *e = list_last_entry(&c->lru, struct kpc_ent, lru);

	hlist_del(&e->hash);
	c->used -= e->k.size;
	c->nr--;
	if (e->refs) {
		list_del_init(&e->lru);
		e->gone = true;
	} else {
		list_move(&e->lru, out);
	}
}

static void kpc_free_list(struct list_head *l)
{
	struct kpc_ent *e, *n;

	list_for_each_entry_safe(e, n, l, lru) {
		kvfree(e->data);
		kfree(e);
	}
}

static unsigned long kpc_count(struct shrinker *s, struct shrink_control *sc)
{
	struct kpc *c = s->private_data;

	return READ_ONCE(c->nr) ?: SHRINK_EMPTY;
}

static unsigned long kpc_scan(struct shrinker *s, struct shrink_control *sc)
{
	struct kpc *c = s->private_data;
	unsigned long freed = 0;
	LIST_HEAD(out);

	spin_lock(&c->lock);
	while (freed < sc->nr_to_scan && !list_empty(&c->lru)) {
		kpc_evict_one(c, &out);
		freed++;
	}
	spin_unlock(&c->lock);
	kpc_free_list(&out);
	return freed;
}

static void *kpc_create(u64 bytes)
{
	struct kpc *c = kzalloc(sizeof(*c), GFP_KERNEL);
	unsigned int i;

	if (!c)
		return NULL;
	spin_lock_init(&c->lock);
	INIT_LIST_HEAD(&c->lru);
	for (i = 0; i < ARRAY_SIZE(c->b); i++)
		INIT_HLIST_HEAD(&c->b[i]);
	c->max = bytes;
	c->shrinker = shrinker_alloc(0, "refs-pcache");
	if (!c->shrinker) {
		kfree(c);
		return NULL;
	}
	c->shrinker->count_objects = kpc_count;
	c->shrinker->scan_objects = kpc_scan;
	c->shrinker->private_data = c;
	shrinker_register(c->shrinker);
	return c;
}

static void kpc_destroy(void *cache)
{
	struct kpc *c = cache;
	LIST_HEAD(out);

	if (!c)
		return;
	shrinker_free(c->shrinker);	/* no scan runs after this */
	/* every page is released by now; a referenced one is left, not freed */
	while (!list_empty(&c->lru)) {
		struct kpc_ent *e = list_last_entry(&c->lru, struct kpc_ent,
						    lru);

		WARN_ON_ONCE(e->refs);
		kpc_evict_one(c, &out);
	}
	kpc_free_list(&out);
	kfree(c);
}

static const void *kpc_get(void *cache, const struct refs_pcache_key *k,
			   void **ref)
{
	struct kpc *c = cache;
	struct kpc_ent *e;

	spin_lock(&c->lock);
	e = kpc_find(c, k);
	if (e) {
		e->refs++;
		list_move(&e->lru, &c->lru);
	}
	spin_unlock(&c->lock);
	*ref = e;
	return e ? e->data : NULL;
}

static int kpc_put(void *cache, const struct refs_pcache_key *k, void *buf,
		   void **ref)
{
	struct kpc *c = cache;
	struct kpc_ent *e;
	LIST_HEAD(out);

	if (k->size > c->max)
		return -ENOSPC;
	e = kmalloc(sizeof(*e), GFP_KERNEL);	/* outside the lock */
	if (!e)
		return -ENOMEM;
	e->k = *k;
	e->data = buf;		/* taken over, no copy */
	e->refs = 1;
	e->gone = false;
	spin_lock(&c->lock);
	if (kpc_find(c, k)) {
		spin_unlock(&c->lock);
		kfree(e);	/* the caller keeps @buf */
		return -EEXIST;
	}
	hlist_add_head(&e->hash, &c->b[kpc_bucket(k)]);
	list_add(&e->lru, &c->lru);
	c->used += k->size;
	c->nr++;
	/* the new entry is referenced: evicting it only marks it gone */
	while (c->used > c->max)
		kpc_evict_one(c, &out);
	spin_unlock(&c->lock);
	kpc_free_list(&out);
	*ref = e;
	return 0;
}

static void kpc_release(void *cache, void *ref)
{
	struct kpc *c = cache;
	struct kpc_ent *e = ref;
	bool drop;

	spin_lock(&c->lock);
	drop = !--e->refs && e->gone;
	spin_unlock(&c->lock);
	if (drop) {
		kvfree(e->data);
		kfree(e);
	}
}

const struct refs_pcache_ops refs_kpcache_ops = {
	.create = kpc_create,
	.destroy = kpc_destroy,
	.get = kpc_get,
	.put = kpc_put,
	.release = kpc_release,
};
