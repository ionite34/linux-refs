// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_supb.c - superblock checks and the choice of a copy (spec 003
 * FR-020, FR-021).
 */
#include "refs_le.h"
#include "refs_ref.h"
#include "refs_supb.h"
#include "refs_util.h"

/**
 * refs_supb_parse() - check one superblock copy
 * @buf: the cluster read from @lcn (v->cluster_size bytes)
 * @v: geometry
 * @lcn: where the copy was read
 * @sb: result
 *
 * Checks: signature and header version (F-SUPB-001, F-BTREE-002), self LCN
 * (F-SUPB-006), self reference inside the cluster and naming @lcn
 * (F-SUPB-012, F-SUPB-013, F-SUPB-015), self checksum (F-CSUM-013), the
 * checkpoint LCN list (F-SUPB-010, F-SUPB-011, F-SUPB-014).
 *
 * Return: 0, -REFS_EFSCORRUPTED, -REFS_EFSBADCRC or -EOPNOTSUPP.
 */
int refs_supb_parse(const u8 *buf, const struct refs_vbr *v, u64 lcn,
		    struct refs_supb *sb)
{
	u32 size = v->cluster_size, ref_off, ref_len, list_off, count, i;
	struct refs_pageref self;
	int ret;

	if (memcmp(buf + REFS_HDR_SIG_OFF, REFS_SIG_SUPB, REFS_SIG_LEN) ||
	    refs_le32(buf + REFS_HDR_VERSION_OFF) != REFS_HDR_VERSION ||
	    refs_le64(buf + REFS_HDR_SELF_LCN_OFF) != lcn)
		return -REFS_EFSCORRUPTED;

	ref_off = refs_le32(buf + REFS_SUPB_SELF_REF_OFF);
	ref_len = refs_le32(buf + REFS_SUPB_SELF_REF_LEN);
	if (ref_len != REFS_REF_SIZE_SMALL && ref_len != REFS_REF_SIZE_LARGE)
		return -REFS_EFSCORRUPTED;
	if (ref_off < REFS_SUPB_SELF_REF_LEN + 4 ||
	    !refs_in_bounds(size, ref_off, ref_len))
		return -REFS_EFSCORRUPTED;
	ret = refs_pageref_parse(buf + ref_off, size - ref_off, ref_len, 1,
				 &self);
	if (ret)
		return ret;
	if (self.lcn[0] != lcn)
		return -REFS_EFSCORRUPTED;
	ret = refs_self_csum_verify(buf, size, ref_off, ref_len, &self);
	if (ret)
		return ret;

	list_off = refs_le32(buf + REFS_SUPB_CKPT_LIST_OFF);
	count = refs_le32(buf + REFS_SUPB_CKPT_COUNT_OFF);
	if (count != REFS_SUPB_CKPT_COUNT || list_off < REFS_SUPB_SELF_REF_LEN + 4 ||
	    !refs_in_bounds(size, list_off, 8 * count))
		return -REFS_EFSCORRUPTED;

	memset(sb, 0, sizeof(*sb));
	sb->lcn = lcn;
	for (i = 0; i < count; i++) {
		sb->ckpt_lcn[i] = refs_le64(buf + list_off + 8 * i);
		if (!sb->ckpt_lcn[i] || sb->ckpt_lcn[i] >= v->clusters)
			return -REFS_EFSCORRUPTED;
	}
	memcpy(sb->guid, buf + REFS_SUPB_GUID_OFF, sizeof(sb->guid));
	for (i = 0; i < 4; i++)
		sb->volsig ^= refs_le32(sb->guid + 4 * i);
	return 0;
}

/**
 * refs_supb_read() - find a valid superblock
 * @dev: the volume device
 * @v: geometry from the VBR
 * @sb: result
 *
 * Tries the primary at LCN 30, then the backups at (volume clusters - 2)
 * and (volume clusters - 3) (F-SUPB-002 to F-SUPB-004) and takes the first
 * valid copy (F-SUPB-017). The backups are only tried when the volume is a
 * whole number of clusters, because the rounding rule is not verified
 * (F-SUPB-005).
 *
 * Return: 0, or the primary copy's error when no copy is valid.
 */
int refs_supb_read(struct refs_dev *dev, const struct refs_vbr *v,
		   struct refs_supb *sb)
{
	u64 lcns[3];
	int ncopies = 1, i, ret, first_err = 0;
	u8 *buf;

	lcns[0] = REFS_SUPB_LCN;
	if (v->exact_clusters && v->clusters > REFS_SUPB_LCN +
					       REFS_SUPB_BACKUP2_FROM_END) {
		lcns[1] = v->clusters - REFS_SUPB_BACKUP1_FROM_END;
		lcns[2] = v->clusters - REFS_SUPB_BACKUP2_FROM_END;
		ncopies = 3;
	}

	buf = refs_zalloc(v->cluster_size);
	if (!buf)
		return -ENOMEM;
	for (i = 0; i < ncopies; i++) {
		ret = refs_read_cluster(dev, v, lcns[i], buf);
		if (!ret)
			ret = refs_supb_parse(buf, v, lcns[i], sb);
		if (!ret) {
			sb->copy = i;
			if (i)
				refs_warn("using backup superblock %d at LCN %llu",
					  i, (unsigned long long)lcns[i]);
			break;
		}
		refs_warn("superblock copy %d at LCN %llu is invalid (%d)", i,
			  (unsigned long long)lcns[i], ret);
		if (!first_err)
			first_err = ret;
	}
	refs_free(buf);
	if (i == ncopies) {
		refs_err("no valid superblock");
		return first_err;
	}
	return 0;
}
