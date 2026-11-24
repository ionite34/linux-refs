// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_pcache.c - the userspace verified-page cache (spec 012 T006): a
 * bounded LRU of verified metadata pages per volume, thread-safe for
 * refs-fuse's worker threads. Pages are matched on the whole key
 * (refs_pcache.h): real locations, expected checksum, table and size.
 * Pages are shared by reference (spec 012 T008): an entry taken out of
 * the LRU while referenced is freed by its last release.
 */
#include <pthread.h>
#include <stdlib.h>

#include "refs_pcache.h"
#include "refs_user.h"

#define NBUCKETS	4096

struct ent {
	struct refs_pcache_key k;
	struct ent *hnext;
	struct ent *prev;
	struct ent *next;
	unsigned int refs;	/* references handed out */
	bool gone;		/* out of the cache, freed by the last release */
	u8 *data;		/* the page, owned by the entry */
};

struct pcache {
	pthread_mutex_t lock;
	u64 max;
	u64 used;
	struct ent lru;		/* sentinel: lru.next newest, lru.prev oldest */
	struct ent *b[NBUCKETS];
};

/* The volume default: on, REFS_PCACHE_DEFAULT_MB (refs_user_set_pcache()) */
static u64 default_bytes = (u64)REFS_PCACHE_DEFAULT_MB << 20;

static u32 bucket(const struct refs_pcache_key *k)
{
	u64 h = k->lcn[0] * 0x9E3779B97F4A7C15ULL ^ k->digest ^
		k->table_id * 0xC2B2AE3D27D4EB4FULL;

	return (h ^ h >> 29) % NBUCKETS;
}

static bool same(const struct refs_pcache_key *a,
		 const struct refs_pcache_key *b)
{
	unsigned int i;

	for (i = 0; i < REFS_REF_LCNS; i++)
		if (a->lcn[i] != b->lcn[i])
			return false;
	return a->digest == b->digest && a->table_id == b->table_id &&
	       a->size == b->size && a->csum_type == b->csum_type;
}

static void unlink_lru(struct ent *e)
{
	e->prev->next = e->next;
	e->next->prev = e->prev;
}

static void push_front(struct pcache *c, struct ent *e)
{
	e->next = c->lru.next;
	e->prev = &c->lru;
	c->lru.next->prev = e;
	c->lru.next = e;
}

static struct ent *find(struct pcache *c, const struct refs_pcache_key *k)
{
	struct ent *e;

	for (e = c->b[bucket(k)]; e; e = e->hnext)
		if (same(&e->k, k))
			return e;
	return NULL;
}

static void ent_free(struct ent *e)
{
	free(e->data);
	free(e);
}

/* Out of the hash and the LRU; freed now or by its last release */
static void evict(struct pcache *c, struct ent *e)
{
	struct ent **pp = &c->b[bucket(&e->k)];

	while (*pp != e)
		pp = &(*pp)->hnext;
	*pp = e->hnext;
	unlink_lru(e);
	c->used -= e->k.size;
	if (e->refs)
		e->gone = true;
	else
		ent_free(e);
}

static void *pc_create(u64 bytes)
{
	struct pcache *c = calloc(1, sizeof(*c));

	if (!c)
		return NULL;
	if (pthread_mutex_init(&c->lock, NULL)) {
		free(c);
		return NULL;
	}
	c->max = bytes;
	c->lru.next = &c->lru;
	c->lru.prev = &c->lru;
	return c;
}

static void pc_destroy(void *cache)
{
	struct pcache *c = cache;

	if (!c)
		return;
	while (c->lru.prev != &c->lru)
		evict(c, c->lru.prev);
	pthread_mutex_destroy(&c->lock);
	free(c);
}

static const void *pc_get(void *cache, const struct refs_pcache_key *k,
			  void **ref)
{
	struct pcache *c = cache;
	struct ent *e;

	pthread_mutex_lock(&c->lock);
	e = find(c, k);
	if (e) {
		e->refs++;
		unlink_lru(e);
		push_front(c, e);
	}
	pthread_mutex_unlock(&c->lock);
	*ref = e;
	return e ? e->data : NULL;
}

static int pc_put(void *cache, const struct refs_pcache_key *k, void *buf,
		  void **ref)
{
	struct pcache *c = cache;
	struct ent *e;

	if (k->size > c->max)
		return -ENOSPC;
	e = malloc(sizeof(*e));
	if (!e)
		return -ENOMEM;
	pthread_mutex_lock(&c->lock);
	if (find(c, k)) {
		pthread_mutex_unlock(&c->lock);
		free(e);
		return -EEXIST;
	}
	e->k = *k;
	e->data = buf;
	e->refs = 1;
	e->gone = false;
	e->hnext = c->b[bucket(k)];
	c->b[bucket(k)] = e;
	push_front(c, e);
	c->used += k->size;
	/* the new entry is referenced: evicting it only marks it gone */
	while (c->used > c->max)
		evict(c, c->lru.prev);
	pthread_mutex_unlock(&c->lock);
	*ref = e;
	return 0;
}

static void pc_release(void *cache, void *ref)
{
	struct pcache *c = cache;
	struct ent *e = ref;
	bool drop;

	pthread_mutex_lock(&c->lock);
	drop = !--e->refs && e->gone;
	pthread_mutex_unlock(&c->lock);
	if (drop)
		ent_free(e);
}

const struct refs_pcache_ops refs_user_pcache_ops = {
	.create = pc_create,
	.destroy = pc_destroy,
	.get = pc_get,
	.put = pc_put,
	.release = pc_release,
};

/**
 * refs_user_set_pcache() - the cache size of volumes opened from now on
 * @bytes: bytes per volume; 0 turns the cache off
 */
void refs_user_set_pcache(u64 bytes)
{
	default_bytes = bytes;
}

/**
 * refs_pcache_default() - the environment's cache for refs_volume_open()
 * @bytes: set to the size per volume
 *
 * Return: the operations, or NULL when the cache is off.
 */
const struct refs_pcache_ops *refs_pcache_default(u64 *bytes)
{
	*bytes = default_bytes;
	return default_bytes ? &refs_user_pcache_ops : NULL;
}
