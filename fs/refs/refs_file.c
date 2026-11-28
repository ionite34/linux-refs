// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_file.c - file data and link targets of the kernel driver (spec 008
 * FR-013, FR-020, T008). Data goes through the page cache: the stream
 * layer fills each folio (holes and unwritten ranges as zeros, data
 * checksums verified). A file's stream is opened once, on first use, and
 * kept with its inode until eviction. Every core call holds the volume
 * lock (FR-032).
 */
#include <linux/fs.h>
#include <linux/highmem.h>
#include <linux/mm.h>
#include <linux/pagemap.h>
#include <linux/slab.h>

#include "refs_fs.h"
#include "refs_name.h"
#include "refs_reparse.h"

#define LINK_UNITS	4096	/* longest target, in UTF-16 code units */

/* The errors a reader sees: damage and anything unexpected become EIO */
static int refs_user_err(int ret)
{
	switch (ret) {
	case -ENOMEM:
	case -EOPNOTSUPP:
	case -EIO:
	case -ENAMETOOLONG:
		return ret;
	default:
		return -EIO;
	}
}

/* A rate-limited line naming the file and the reason (spec 008 US2) */
static void refs_file_warn(struct inode *inode, const char *what, int ret)
{
	struct refs_inode_info *ri = REFS_I(inode);
	char name[96];

	if (ri->e.name)
		refs_utf16_to_display(ri->e.name, ri->e.name_len, name,
				      sizeof(name));
	else
		name[0] = 0;
	/* i_ino is unsigned long up to 6.18 and u64 from 7.x */
	pr_warn_ratelimited("refs: %pg: inode %llu (\"%s\"): %s failed (%d)\n",
			    inode->i_sb->s_bdev, (unsigned long long)inode->i_ino,
			    name, what, ret);
}

/* The inode's data stream, opened on first use; caller holds the lock */
static int refs_stream_get(struct inode *inode, struct refs_stream **s)
{
	struct refs_inode_info *ri = REFS_I(inode);
	int ret;

	if (!ri->stream) {
		/* a stream or snapshot file of the stream folder */
		if (ri->kind == REFS_K_SFILE || ri->kind == REFS_K_SNAPFILE)
			ret = refs_stream_open(REFS_SB(inode->i_sb)->ns, &ri->e,
					       ri->kind == REFS_K_SFILE ?
					       REFS_S_NAMED : REFS_S_SNAPSHOT,
					       ri->sname, ri->slen,
					       &ri->stream);
		else
			ret = refs_stream_open(REFS_SB(inode->i_sb)->ns, &ri->e,
					       REFS_S_DATA, NULL, 0, &ri->stream);
		if (ret) {
			ri->stream = NULL;
			return ret;
		}
	}
	*s = ri->stream;
	return 0;
}

/**
 * refs_file_evict() - close the stream of an inode being evicted
 * @inode: the inode
 */
void refs_file_evict(struct inode *inode)
{
	struct refs_inode_info *ri = REFS_I(inode);

	/*
	 * No volume lock: closing only frees the stream's own memory, and
	 * eviction can run from reclaim inside a section that holds it
	 */
	refs_stream_close(ri->stream);
	ri->stream = NULL;
}

/* Fill @folio from the stream, page by page (highmem safe); lock held */
static int refs_fill_folio(struct inode *inode, struct folio *folio)
{
	loff_t pos = folio_pos(folio);
	struct refs_stream *s;
	size_t off;
	int ret;

	ret = refs_stream_get(inode, &s);
	for (off = 0; !ret && off < folio_size(folio); off += PAGE_SIZE) {
		char *kaddr = kmap_local_folio(folio, off);
		u32 done = 0;

		if (pos + off < i_size_read(inode))
			ret = refs_stream_read(s, pos + off, kaddr, PAGE_SIZE,
					       &done);
		if (!ret && done < PAGE_SIZE)
			memset(kaddr + done, 0, PAGE_SIZE - done);
		kunmap_local(kaddr);
	}
	if (ret) {
		refs_file_warn(inode, "read", ret);
		ret = refs_user_err(ret);
	}
	folio_end_read(folio, !ret);
	return ret;
}

static int refs_read_folio(struct file *file, struct folio *folio)
{
	struct inode *inode = folio->mapping->host;
	struct refs_sb_info *sbi = REFS_SB(inode->i_sb);
	int ret;

	mutex_lock(&sbi->lock);
	ret = refs_fill_folio(inode, folio);
	mutex_unlock(&sbi->lock);
	return ret;
}

/* Copy @folio from the chunk in @buf that starts at @start; lock held */
static void refs_copy_folio(struct folio *folio, const u8 *buf, loff_t start,
			    size_t valid)
{
	size_t at = folio_pos(folio) - start, off;

	for (off = 0; off < folio_size(folio); off += PAGE_SIZE) {
		char *kaddr = kmap_local_folio(folio, off);
		size_t n = 0;

		if (at + off < valid)
			n = min_t(size_t, PAGE_SIZE, valid - at - off);
		memcpy(kaddr, buf + at + off, n);
		memset(kaddr + n, 0, PAGE_SIZE - n);
		kunmap_local(kaddr);
	}
	folio_end_read(folio, true);
}

/*
 * The whole window in chunks of REFS_RA_BUF through one stream read each
 * (a read walks the extent tree: one per page would cost 32 times more
 * than refs-fuse's 128 KiB reads). A chunk that fails is read again
 * folio by folio, so only the damaged range fails.
 */
static void refs_readahead(struct readahead_control *rac)
{
	struct inode *inode = rac->mapping->host;
	struct refs_sb_info *sbi = REFS_SB(inode->i_sb);
	loff_t end = readahead_pos(rac) + readahead_length(rac);
	loff_t start = 0, size = i_size_read(inode);
	struct refs_stream *s = NULL;
	struct folio *folio;
	u32 valid = 0;
	bool have = false;
	int ret;

	mutex_lock(&sbi->lock);
	ret = refs_stream_get(inode, &s);
	while ((folio = readahead_folio(rac))) {
		loff_t pos = folio_pos(folio);

		if (ret || !sbi->ra_buf) {
			refs_fill_folio(inode, folio);	/* fails it, or reads */
			continue;
		}
		if (!have || pos + folio_size(folio) > start + REFS_RA_BUF) {
			u32 len = min_t(loff_t, REFS_RA_BUF, end - pos);

			start = pos;
			valid = 0;
			have = pos >= size ||
			       !refs_stream_read(s, pos, sbi->ra_buf, len, &valid);
		}
		if (have)
			refs_copy_folio(folio, sbi->ra_buf, start, valid);
		else
			refs_fill_folio(inode, folio);
	}
	mutex_unlock(&sbi->lock);
}

const struct address_space_operations refs_aops = {
	.read_folio = refs_read_folio,
	.readahead = refs_readahead,
};

/* Open: the stream must open (a refused form fails here, for this file) */
static int refs_file_open(struct inode *inode, struct file *file)
{
	struct refs_sb_info *sbi = REFS_SB(inode->i_sb);
	struct refs_stream *s;
	int ret;

	ret = generic_file_open(inode, file);
	if (ret)
		return ret;
	mutex_lock(&sbi->lock);
	ret = refs_stream_get(inode, &s);
	mutex_unlock(&sbi->lock);
	if (ret) {
		refs_file_warn(inode, "open", ret);
		return refs_user_err(ret);
	}
	return 0;
}

/* Extents looked at between checks for a fatal signal (finding 11) */
#define SEEK_BATCH	1024

/* SEEK_DATA and SEEK_HOLE from the extent map (FR-020), as refs-fuse */
static loff_t refs_seek_data_hole(struct file *file, loff_t off, int whence)
{
	struct inode *inode = file_inode(file);
	struct refs_sb_info *sbi = REFS_SB(inode->i_sb);
	bool mapped, want_data = whence == SEEK_DATA;
	loff_t size = i_size_read(inode);
	u64 pos = off, start, len;
	struct refs_stream *s;
	u32 steps = 0;
	int ret;

	if (off < 0 || off >= size)
		return -ENXIO;
	mutex_lock(&sbi->lock);
	ret = refs_stream_get(inode, &s);
	while (!ret) {
		/*
		 * A file of millions of extents: killable, and the volume lock
		 * is let go now and then (review finding 11); the stream stays
		 * on the inode, which the open file holds
		 */
		if (!(++steps % SEEK_BATCH)) {
			if (fatal_signal_pending(current)) {
				ret = -EINTR;
				break;
			}
			mutex_unlock(&sbi->lock);
			cond_resched();
			mutex_lock(&sbi->lock);
		}
		ret = refs_stream_map(s, pos, &start, &len, &mapped);
		if (ret == -ENXIO) {	/* the end: a hole there, no data */
			ret = want_data ? -ENXIO : 0;
			pos = size;
			break;
		}
		if (ret || mapped == want_data)
			break;
		pos += len;
	}
	mutex_unlock(&sbi->lock);
	if (ret == -ENXIO || ret == -EINTR)
		return ret;
	if (ret)
		return refs_user_err(ret);
	return vfs_setpos(file, pos, inode->i_sb->s_maxbytes);
}

static loff_t refs_file_llseek(struct file *file, loff_t off, int whence)
{
	if (whence == SEEK_DATA || whence == SEEK_HOLE)
		return refs_seek_data_hole(file, off, whence);
	return generic_file_llseek(file, off, whence);
}

const struct file_operations refs_file_fops = {
	.open = refs_file_open,
	.llseek = refs_file_llseek,
	.read_iter = generic_file_read_iter,
	.mmap = generic_file_readonly_mmap,
	.splice_read = filemap_splice_read,
};

const struct inode_operations refs_file_iops = {
	.getattr = refs_getattr,
	.listxattr = refs_listxattr,
};

/* ---------- links (FR-013) ---------- */

/**
 * refs_link_target() - the Linux target of a symlink or junction
 * @inode: the link
 * @depth: how many directories it sits below the volume root
 * @out: set to the target (kmalloc'd, NUL-terminated)
 *
 * The core's rule (refs_reparse_target(), spec 006 FR-023) with the
 * mount's drive letter, as UTF-8 with the stored backslashes kept single,
 * as refs-fuse shows it. The caller holds the volume lock.
 *
 * Return: the target's length, or a negative errno.
 */
int refs_link_target(struct inode *inode, u32 depth, char **out)
{
	struct refs_sb_info *sbi = REFS_SB(inode->i_sb);
	size_t dmax = 3 * LINK_UNITS + 8, k = 0;
	struct refs_reparse rp;
	char *disp, *t;
	const char *p;
	u8 *t16;
	u32 units;
	int ret;

	t16 = kmalloc(2 * LINK_UNITS, GFP_KERNEL);
	disp = kmalloc(dmax, GFP_KERNEL);
	t = kmalloc(dmax, GFP_KERNEL);
	ret = -ENOMEM;
	if (!t16 || !disp || !t)
		goto out;
	ret = refs_reparse_read(sbi->ns, &REFS_I(inode)->e, &rp);
	if (ret)
		goto out;
	ret = refs_reparse_target(&rp, sbi->opts.drive, depth, t16, LINK_UNITS,
				  &units);
	refs_reparse_free(&rp);
	if (ret)
		goto out;
	if (refs_utf16_to_display(t16, units, disp, dmax) >= dmax) {
		ret = -ENAMETOOLONG;
		goto out;
	}
	/* the display form doubles backslashes: undo for the target text */
	for (p = disp; *p; p++) {
		if (p[0] == '\\' && p[1] == '\\')
			p++;
		t[k++] = *p;
	}
	t[k] = 0;
	*out = t;
	t = NULL;
	ret = k;
out:
	kfree(t);
	kfree(disp);
	kfree(t16);
	return ret;
}

/**
 * refs_dentry_depth() - directories between a dentry and the volume root
 * @dentry: a dentry with its parent set (0 for a name in the root)
 *
 * Return: the depth.
 */
u32 refs_dentry_depth(struct dentry *dentry)
{
	struct dentry *d;
	unsigned int seq;
	u32 depth;

	/*
	 * The volume is read-only, but the dcache still moves a directory's
	 * dentry when a second name of it is looked up (d_splice_alias():
	 * __d_unalias(), __d_move()), so its parent may change and be freed
	 * meanwhile: walk under RCU and retry when a move happened (review
	 * finding 5), as dentry_path() does
	 */
	rcu_read_lock();
	do {
		seq = read_seqbegin(&rename_lock);
		depth = 0;
		for (d = READ_ONCE(dentry->d_parent); !IS_ROOT(d);
		     d = READ_ONCE(d->d_parent))
			depth++;
	} while (read_seqretry(&rename_lock, seq));
	rcu_read_unlock();
	return depth;
}

static const char *refs_get_link(struct dentry *dentry, struct inode *inode,
				 struct delayed_call *done)
{
	struct refs_sb_info *sbi;
	char *target;
	int ret;

	if (!dentry)
		return ERR_PTR(-ECHILD);	/* not in RCU walk: it may sleep */
	sbi = REFS_SB(inode->i_sb);
	mutex_lock(&sbi->lock);
	ret = refs_link_target(inode, refs_dentry_depth(dentry), &target);
	mutex_unlock(&sbi->lock);
	if (ret < 0) {
		refs_file_warn(inode, "link target", ret);
		return ERR_PTR(refs_user_err(ret));
	}
	set_delayed_call(done, kfree_link, target);
	return target;
}

const struct inode_operations refs_symlink_iops = {
	.get_link = refs_get_link,
	.getattr = refs_getattr,
};
