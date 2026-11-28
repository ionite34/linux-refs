// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_inode.c - inodes of the kernel driver (spec 008 FR-011 to FR-013,
 * T007): one inode per file ID (every name of a hard-linked file shares
 * it, F-NS-019), attributes from the record, the birth time, and the
 * name comparison of case-insensitive directories.
 */
#include <linux/fs.h>
#include <linux/hash.h>
#include <linux/mm.h>
#include <linux/namei.h>
#include <linux/slab.h>
#include <linux/stringhash.h>

#include "refs_compat.h"
#include "refs_ea.h"
#include "refs_fs.h"
#include "refs_name.h"
#include "refs_reparse.h"

#define FILETIME_UNIX	116444736000000000ULL

static struct kmem_cache *refs_inode_cachep;

static void refs_inode_init_once(void *p)
{
	struct refs_inode_info *ri = p;

	inode_init_once(&ri->vfs_inode);
}

int refs_inode_cache_init(void)
{
	refs_inode_cachep = kmem_cache_create("refs_inode_cache",
					      sizeof(struct refs_inode_info), 0,
					      SLAB_RECLAIM_ACCOUNT | SLAB_ACCOUNT,
					      refs_inode_init_once);
	return refs_inode_cachep ? 0 : -ENOMEM;
}

void refs_inode_cache_destroy(void)
{
	rcu_barrier();		/* inodes freed by RCU first */
	kmem_cache_destroy(refs_inode_cachep);
}

struct inode *refs_alloc_inode(struct super_block *sb)
{
	struct refs_inode_info *ri = alloc_inode_sb(sb, refs_inode_cachep,
						     GFP_KERNEL);

	if (!ri)
		return NULL;
	ri->stream = NULL;	/* the slab reuses objects */
	ri->kind = REFS_K_REAL;
	ri->sname = NULL;
	ri->slen = 0;
	ri->mirror = NULL;
	return &ri->vfs_inode;
}

void refs_free_inode(struct inode *inode)
{
	kfree(REFS_I(inode)->sname);
	kmem_cache_free(refs_inode_cachep, REFS_I(inode));
}

void refs_evict_inode(struct inode *inode)
{
	truncate_inode_pages_final(&inode->i_data);
	refs_file_evict(inode);
	refs_dirlist_free(REFS_I(inode)->mirror);
	REFS_I(inode)->mirror = NULL;
	clear_inode(inode);
}

/**
 * refs_ft_ts() - a Windows FILETIME as a timespec64
 * @ft: 100-nanosecond intervals since 1601
 * @ts: the result
 */
void refs_ft_ts(u64 ft, struct timespec64 *ts)
{
	s64 t = (s64)(ft - FILETIME_UNIX);
	s32 rem;

	ts->tv_sec = div_s64_rem(t, 10000000, &rem);
	if (rem < 0) {
		ts->tv_sec--;
		rem += 10000000;
	}
	ts->tv_nsec = (long)rem * 100;
}

/* A file ID whose inode number comes from the per-mount table */
struct refs_ino_node {
	struct rb_node rb;
	u64 dir_id;
	u64 file_number;	/* 0 for a directory */
	bool is_dir;		/* part of the key: no file number is reserved */
	u64 ino;
};

static int refs_ino_cmp(u64 d1, u64 f1, bool dir, const struct refs_ino_node *n)
{
	if (d1 != n->dir_id)
		return d1 < n->dir_id ? -1 : 1;
	if (dir != n->is_dir)
		return dir ? -1 : 1;
	if (f1 != n->file_number)
		return f1 < n->file_number ? -1 : 1;
	return 0;
}

/* The table's number for a file ID, made when new; 0 when out of memory */
static u64 refs_ino_mapped(struct refs_sb_info *sbi, u64 dir_id, u64 fnum,
			   bool dir)
{
	struct rb_node **p = &sbi->ino_map.rb_node, *parent = NULL;
	struct refs_ino_node *n;
	int c;

	while (*p) {
		n = rb_entry(*p, struct refs_ino_node, rb);
		parent = *p;
		c = refs_ino_cmp(dir_id, fnum, dir, n);
		if (!c)
			return n->ino;
		p = c < 0 ? &(*p)->rb_left : &(*p)->rb_right;
	}
	n = kmalloc(sizeof(*n), GFP_KERNEL);
	if (!n)
		return 0;
	n->dir_id = dir_id;
	n->file_number = fnum;
	n->is_dir = dir;
	n->ino = BIT_ULL(62) | ++sbi->ino_next;
	rb_link_node(&n->rb, parent, p);
	rb_insert_color(&n->rb, &sbi->ino_map);
	return n->ino;
}

/**
 * refs_ino_map_free() - free the per-mount inode-number table
 * @sbi: the volume
 */
void refs_ino_map_free(struct refs_sb_info *sbi)
{
	struct refs_ino_node *n, *tmp;

	rbtree_postorder_for_each_entry_safe(n, tmp, &sbi->ino_map, rb)
		kfree(n);
	sbi->ino_map = RB_ROOT;
}

/**
 * refs_ino_of() - the inode number of an entry (spec 008 plan "Inodes",
 *	spec 010 FR-021)
 * @sbi: the volume (its lock held, or the mount not yet visible)
 * @e: the entry
 *
 * Directories: their object ID, below 2^58 (true on every volume seen).
 * Files: bit 63, the directory ID shifted by 32 and the file number, when
 * both fit. Anything else: bit 62 and a number from a per-mount counter,
 * kept in a table for the life of the mount, so two file IDs never share
 * an inode number (no hash: a collision would make tar or rsync take two
 * files for hard links). The virtual inodes of the stream folder use bit
 * 61 (refs_virt_ino()).
 *
 * Return: the inode number, or 0 when out of memory.
 */
u64 refs_ino_of(struct refs_sb_info *sbi, const struct refs_entry *e)
{
	if (e->is_dir)
		return e->dir_id && e->dir_id < BIT_ULL(58) ? e->dir_id :
		       refs_ino_mapped(sbi, e->dir_id, 0, true);
	if (e->dir_id < BIT_ULL(31) && e->file_number < BIT_ULL(32))
		return BIT_ULL(63) | e->dir_id << 32 | e->file_number;
	return refs_ino_mapped(sbi, e->dir_id, e->file_number, false);
}

/**
 * refs_entry_is_link() - a symlink or junction (F-REC-087)
 * @e: the entry
 *
 * Return: true when the record or the name reference carries their tag.
 */
bool refs_entry_is_link(const struct refs_entry *e)
{
	return refs_entry_ftype(e) == REFS_FT_LINK;
}

/*
 * What identifies an inode: the kind, the file ID (of the owner for a
 * virtual inode) and, for a stream file, the stream name
 */
struct refs_iget_key {
	u64 dir_id;
	u64 file_number;
	u64 ino;
	u8 kind;
	const u8 *sname;
	u16 slen;
};

static int refs_iget_test(struct inode *inode, void *data)
{
	const struct refs_iget_key *k = data;
	const struct refs_inode_info *ri = REFS_I(inode);
	const struct refs_entry *e = &ri->e;

	return ri->kind == k->kind && e->dir_id == k->dir_id &&
	       (e->is_dir ? 0 : e->file_number) == k->file_number &&
	       ri->slen == k->slen &&
	       (!k->slen || !memcmp(ri->sname, k->sname, 2U * k->slen));
}

/* Called under the inode hash lock: no sleeping allocation */
static int refs_iget_set(struct inode *inode, void *data)
{
	const struct refs_iget_key *k = data;
	struct refs_inode_info *ri = REFS_I(inode);

	if (k->slen) {
		ri->sname = kmemdup(k->sname, 2U * k->slen, GFP_ATOMIC);
		if (!ri->sname)
			return -ENOMEM;
	}
	ri->kind = k->kind;
	ri->slen = k->slen;
	ri->e.dir_id = k->dir_id;
	ri->e.file_number = k->file_number;
	inode->i_ino = k->ino;	/* iget5_locked() only hashes on it */
	return 0;
}

/**
 * refs_virt_ino() - the inode number of a virtual inode (spec 009, spec
 *	014 T003)
 * @kind: REFS_K_MIRROR, REFS_K_SLIST, REFS_K_SFILE, REFS_K_SNAPLIST or
 *	REFS_K_SNAPFILE
 * @owner: the entry it belongs to
 * @sname: a stream or snapshot file's name as stored, or NULL
 * @slen: its length in code units
 *
 * Bit 61, the kind in bits 58 to 60, and a hash of the rest (hash_64()
 * gives 32 bits): apart from the directories' IDs and the files' bit 63 or
 * 62 (refs_ino_of()). The kinds of 1.0 have bit 60 clear, so their numbers
 * are those of 1.0; a snapshot and a stream of one name differ in the
 * kind. The inode cache keys on the full key, so a collision can only
 * make two inode numbers equal.
 *
 * Return: the inode number.
 */
u64 refs_virt_ino(u8 kind, const struct refs_entry *owner, const u8 *sname,
		  u16 slen)
{
	u64 h = hash_64(owner->dir_id ^
			hash_64(owner->is_dir ? 0 : owner->file_number, 64), 64);
	u32 i;

	for (i = 0; i < 2U * slen; i++)
		h = (h ^ sname[i]) * 0x100000001B3ULL;
	return BIT_ULL(61) | (u64)kind << 58 | hash_64(h, 58);
}

/* The entry @e (its name copied) into @ri */
static void refs_set_entry(struct refs_inode_info *ri,
			   const struct refs_entry *e)
{
	ri->e = *e;
	if (e->name && e->name_len) {
		memcpy(ri->name16, e->name, 2 * e->name_len);
		ri->e.name = ri->name16;
	} else {
		ri->e.name = NULL;
	}
}

static void refs_set_times(struct inode *inode, const struct refs_record *r)
{
	struct timespec64 ts;

	refs_ft_ts(r->t.access, &ts);
	inode_set_atime_to_ts(inode, ts);
	refs_ft_ts(r->t.write, &ts);
	inode_set_mtime_to_ts(inode, ts);
	refs_ft_ts(r->t.change, &ts);
	inode_set_ctime_to_ts(inode, ts);
}

int refs_getattr(struct mnt_idmap *idmap, const struct path *path,
		 struct kstat *stat, u32 request_mask, unsigned int flags)
{
	struct inode *inode = d_inode(path->dentry);

	generic_fillattr(idmap, request_mask, inode, stat);
	if (request_mask & STATX_BTIME) {
		refs_ft_ts(REFS_I(inode)->e.rec.t.creation, &stat->btime);
		stat->result_mask |= STATX_BTIME;
	}
	return 0;
}

/*
 * Mount option wsl (spec 015 T004, decision 2): the owner, group and
 * permission bits WSL keeps in $LXUID, $LXGID and $LXMOD (F-FEAT-058),
 * each where present with its length; the file type stays ReFS's, and the
 * set-ID and sticky bits of a foreign disk are not taken over. Damaged EAs
 * (logged) leave the mount's values.
 */
static void refs_apply_wsl(struct refs_sb_info *sbi, struct inode *inode,
			   const struct refs_entry *e)
{
	struct refs_ea_set set;
	struct refs_ea_wsl w;
	kuid_t uid;
	kgid_t gid;

	if (refs_ea_read(sbi->ns, e, &set))
		return;
	refs_ea_wsl(&set, &w);
	refs_ea_free(&set);
	uid = make_kuid(&init_user_ns, w.uid);
	gid = make_kgid(&init_user_ns, w.gid);
	if ((w.have & REFS_WSL_UID) && uid_valid(uid))
		inode->i_uid = uid;
	if ((w.have & REFS_WSL_GID) && gid_valid(gid))
		inode->i_gid = gid;
	if (w.have & REFS_WSL_MODE)
		inode->i_mode = (inode->i_mode & S_IFMT) | (w.mode & 0777);
}

/**
 * refs_iget() - the inode of an entry, from the cache or new
 * @sb: the superblock
 * @e: the entry (its record resolved)
 * @depth: directories between the entry and the root (sizes a link's
 *	target); the caller holds the volume lock
 *
 * Return: the inode, or an ERR_PTR.
 */
struct inode *refs_iget(struct super_block *sb, const struct refs_entry *e,
			u32 depth)
{
	struct refs_sb_info *sbi = REFS_SB(sb);
	struct refs_iget_key k = { e->dir_id, e->is_dir ? 0 : e->file_number,
				   refs_ino_of(sbi, e), REFS_K_REAL };
	const struct refs_record *r = &e->rec;
	struct refs_inode_info *ri;
	struct inode *inode;
	char *target;
	int len;

	if (!k.ino)
		return ERR_PTR(-ENOMEM);
	inode = iget5_locked(sb, k.ino, refs_iget_test, refs_iget_set, &k);
	if (!inode)
		return ERR_PTR(-ENOMEM);
	if (!refs_inode_is_new(inode))
		return inode;
	ri = REFS_I(inode);
	refs_set_entry(ri, e);
	ri->stream = NULL;
	inode->i_uid = sbi->opts.uid;
	inode->i_gid = sbi->opts.gid;
	if (refs_entry_is_link(e)) {
		inode->i_mode = S_IFLNK | 0777;
		inode->i_op = &refs_symlink_iops;
		set_nlink(inode, 1);
		/* st_size: the target; unreadable, the link shows as 0 bytes
		 * and readlink reports the error (as refs-fuse)
		 */
		len = refs_link_target(inode, depth, &target);
		if (len >= 0) {
			kfree(target);
			inode->i_size = len;
		}
	} else if (e->is_dir) {
		inode->i_mode = S_IFDIR | (0777 & ~sbi->opts.dmask);
		inode->i_op = &refs_dir_iops;
		inode->i_fop = &refs_dir_fops;
		set_nlink(inode, 1);	/* unknown: find takes no shortcuts */
		ri->case_sensitive = r->flags_raw & REFS_NS_CASE_SENSITIVE;
	} else if (refs_entry_ftype(e) == REFS_FT_SOCK) {
		/* Windows' AF_UNIX socket (spec 018): no data, opens fail */
		init_special_inode(inode, S_IFSOCK | (0666 & ~sbi->opts.fmask),
				   0);
		inode->i_op = &refs_file_iops;
		set_nlink(inode, r->link_count ? r->link_count : 1);
	} else {
		inode->i_mode = S_IFREG | (0666 & ~sbi->opts.fmask);
		inode->i_op = &refs_file_iops;
		inode->i_fop = &refs_file_fops;
		inode->i_mapping->a_ops = &refs_aops;
		set_nlink(inode, r->link_count ? r->link_count : 1);
		inode->i_size = r->size;
		inode->i_blocks = r->alloc_size >> 9;
	}
	if (sbi->opts.wsl && !refs_entry_is_link(e))
		refs_apply_wsl(sbi, inode, e);
	refs_set_times(inode, r);
	unlock_new_inode(inode);
	return inode;
}

/**
 * refs_iget_virt() - an inode of the stream folder (spec 009, spec 014)
 * @sb: the superblock
 * @kind: one of the virtual kinds (enum refs_kind)
 * @owner: the entry it belongs to (its record resolved)
 * @sname: a stream or snapshot file's name as stored, or NULL
 * @slen: its length in code units
 * @ssize: a stream or snapshot file's size
 *
 * Folders follow the owner's case rules (a mirror) or exact names (a
 * stream folder); times are the owner's. The caller holds the volume lock.
 *
 * Return: the inode, or an ERR_PTR.
 */
struct inode *refs_iget_virt(struct super_block *sb, u8 kind,
			     const struct refs_entry *owner, const u8 *sname,
			     u16 slen, u64 ssize)
{
	struct refs_iget_key k = { owner->dir_id,
				   owner->is_dir ? 0 : owner->file_number,
				   refs_virt_ino(kind, owner, sname, slen),
				   kind, sname, slen };
	struct refs_sb_info *sbi = REFS_SB(sb);
	struct refs_inode_info *ri;
	struct inode *inode;

	inode = iget5_locked(sb, k.ino, refs_iget_test, refs_iget_set, &k);
	if (!inode)
		return ERR_PTR(-ENOMEM);
	if (!refs_inode_is_new(inode))
		return inode;
	ri = REFS_I(inode);
	refs_set_entry(ri, owner);
	ri->stream = NULL;
	inode->i_uid = sbi->opts.uid;
	inode->i_gid = sbi->opts.gid;
	set_nlink(inode, 1);
	if (kind == REFS_K_SFILE || kind == REFS_K_SNAPFILE) {
		inode->i_mode = S_IFREG | (0666 & ~sbi->opts.fmask);
		inode->i_op = &refs_file_iops;
		inode->i_fop = &refs_file_fops;
		inode->i_mapping->a_ops = &refs_aops;
		inode->i_size = ssize;
		inode->i_blocks = (ssize + 511) >> 9;
	} else {
		inode->i_mode = S_IFDIR | (0777 & ~sbi->opts.dmask);
		inode->i_op = &refs_sdir_iops;
		inode->i_fop = &refs_sdir_fops;
		ri->case_sensitive = kind == REFS_K_SLIST ||
				     kind == REFS_K_SNAPLIST ||
				     owner->rec.flags_raw & REFS_NS_CASE_SENSITIVE;
	}
	refs_set_times(inode, &owner->rec);
	unlock_new_inode(inode);
	return inode;
}

/* ---------- names in case-insensitive directories (spec 004 FR-031) ---------- */

static u32 refs_up(const u16 *upcase, u32 c)
{
	return c < 0x10000 ? upcase[c] : c;
}

/* Is the directory @dir case-insensitive? (read under RCU: immutable) */
static bool refs_dir_ci(const struct dentry *dir)
{
	struct inode *inode = d_inode_rcu(dir);

	return inode && !REFS_I(inode)->case_sensitive;
}

static int refs_d_hash(const struct dentry *dir, struct qstr *str)
{
	const u16 *upcase = REFS_SB(dir->d_sb)->ns->upcase;
	unsigned long hash;
	size_t pos = 0;
	u32 c;

	if (!refs_dir_ci(dir))
		return 0;	/* the default hash of the exact name */
	hash = init_name_hash(dir);
	while (refs_display_next(str->name, str->len, &pos, &c))
		hash = partial_name_hash(refs_up(upcase, c), hash);
	str->hash = end_name_hash(hash);
	return 0;
}

/**
 * refs_display_eq() - two display-form names equal as the dcache sees them
 * @upcase: the volume's upcase table
 * @ci: the directory is case-insensitive
 * @a: first name
 * @alen: its length in bytes
 * @b: second name
 * @blen: its length in bytes
 *
 * Return: true when equal (the rule of refs_d_compare()).
 */
bool refs_display_eq(const u16 *upcase, bool ci, const char *a, size_t alen,
		     const char *b, size_t blen)
{
	size_t i = 0, j = 0;
	u32 ca, cb;
	bool ma, mb;

	if (!ci)
		return alen == blen && !memcmp(a, b, alen);
	for (;;) {
		ma = refs_display_next(a, alen, &i, &ca);
		mb = refs_display_next(b, blen, &j, &cb);
		if (!ma || !mb)
			return ma == mb;
		if (refs_up(upcase, ca) != refs_up(upcase, cb))
			return false;
	}
}

static int refs_d_compare(const struct dentry *dentry, unsigned int len,
			  const char *str, const struct qstr *name)
{
	const struct dentry *dir = READ_ONCE(dentry->d_parent);
	const u16 *upcase = REFS_SB(dentry->d_sb)->ns->upcase;

	return !refs_display_eq(upcase, refs_dir_ci(dir), str, len,
				name->name, name->len);
}

const struct dentry_operations refs_dentry_ops = {
	.d_hash = refs_d_hash,
	.d_compare = refs_d_compare,
};
