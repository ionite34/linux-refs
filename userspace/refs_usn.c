// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_usn.c - change journal (USN) records (release 1.5 F4, spec 027),
 * after Microsoft's public record layouts (USN_RECORD_V2, USN_RECORD_V3,
 * the header of USN_RECORD_V4; Windows SDK, winioctl.h). Every length and
 * offset is checked against the buffer. Userspace only.
 */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "refs_le.h"
#include "refs_usn.h"
#include "refs_util.h"

#define V2_HDR		0x3C
#define V3_HDR		0x4C
#define V4_HDR		0x40	/* up to its extents */
#define USN_PAGE	4096	/* records do not cross it; zeros pad it */

/**
 * refs_usn_parse() - one record at @buf
 * @buf: the record
 * @avail: bytes from @buf to the end of the buffer (or of its page)
 * @r: filled
 *
 * Return: the record's length (a multiple of 8), 0 for zero padding (no
 * record here), or -EINVAL for a record that does not fit or has a
 * version this reader does not know.
 */
int refs_usn_parse(const u8 *buf, size_t avail, struct refs_usn_rec *r)
{
	u32 len, noff, nlen, hdr;

	memset(r, 0, sizeof(*r));
	if (avail < 8)
		return 0;
	len = refs_le32(buf);
	if (!len)
		return 0;
	if (len % 8 || len > avail)
		return -EINVAL;
	r->len = len;
	r->major = refs_le16(buf + 4);
	r->minor = refs_le16(buf + 6);
	switch (r->major) {
	case 2:
		hdr = V2_HDR;
		if (len < hdr)
			return -EINVAL;
		memcpy(r->file, buf + 0x08, 8);
		memcpy(r->parent, buf + 0x10, 8);
		r->usn = refs_le64(buf + 0x18);
		r->time = refs_le64(buf + 0x20);
		r->reason = refs_le32(buf + 0x28);
		r->source = refs_le32(buf + 0x2C);
		r->attributes = refs_le32(buf + 0x34);
		nlen = refs_le16(buf + 0x38);
		noff = refs_le16(buf + 0x3A);
		break;
	case 3:
		hdr = V3_HDR;
		if (len < hdr)
			return -EINVAL;
		memcpy(r->file, buf + 0x08, 16);
		memcpy(r->parent, buf + 0x18, 16);
		r->usn = refs_le64(buf + 0x28);
		r->time = refs_le64(buf + 0x30);
		r->reason = refs_le32(buf + 0x38);
		r->source = refs_le32(buf + 0x3C);
		r->attributes = refs_le32(buf + 0x44);
		nlen = refs_le16(buf + 0x48);
		noff = refs_le16(buf + 0x4A);
		break;
	case 4:		/* range tracking: no name, no time */
		if (len < V4_HDR)
			return -EINVAL;
		memcpy(r->file, buf + 0x08, 16);
		memcpy(r->parent, buf + 0x18, 16);
		r->usn = refs_le64(buf + 0x28);
		r->reason = refs_le32(buf + 0x30);
		r->source = refs_le32(buf + 0x34);
		return (int)len;
	default:
		return -EINVAL;
	}
	if (nlen % 2 || noff < hdr || noff > len || nlen > len - noff)
		return -EINVAL;
	r->name = buf + noff;
	r->name_units = nlen / 2;
	return (int)len;
}

/**
 * refs_usn_iter() - the records of a stretch of the journal stream
 * @buf: the bytes
 * @len: their number
 * @base: the USN at @buf[0] (F-USN-004, F-USN-005: the stream offset
 *	plus a constant that is a multiple of 4 KiB, so page boundaries of
 *	the stream fall on USNs that are multiples of 4 KiB)
 * @end: the journal's next USN (the end of its records in this stretch),
 *	or U64_MAX when it is not known
 * @fn: called per record
 * @ctx: passed to @fn
 * @next: the USN after the last record seen
 *
 * Records do not cross a 4 KiB page; a record length of zero means the
 * rest of the page is padding (F-USN-003). Each record's USN must be its
 * place (F-USN-004). The stream after the end is not clean (old pages of
 * other tables), so the walk stops at @end, and when the end is not
 * known, at the first record that does not parse or is not at its USN, or
 * at a page that starts with padding.
 *
 * Return: 0 when the walk went through all of @buf, 1 when it stopped
 * (*@next is then where), -EINVAL when it stopped before @end, or @fn's
 * error.
 */
int refs_usn_iter(const u8 *buf, size_t len, u64 base, u64 end,
		  refs_usn_fn fn, void *ctx, u64 *next)
{
	struct refs_usn_rec r;
	size_t off = 0, pend;
	int n, ret;

	*next = base;
	while (off < len) {
		pend = off + (USN_PAGE - (size_t)((base + off) % USN_PAGE));
		if (pend > len)
			pend = len;
		for (; off < pend; off += (size_t)n) {
			if (base + off >= end)
				return 1;
			n = refs_usn_parse(buf + off, pend - off, &r);
			if (!n && (base + off) % USN_PAGE == 0)	/* nothing more */
				return end == U64_MAX ? 1 : -EINVAL;
			if (!n)
				break;
			if (n < 0 || r.usn != base + off)
				return end == U64_MAX ? 1 : -EINVAL;
			ret = fn(ctx, &r);
			if (ret)
				return ret;
			*next = base + off + (size_t)n;
		}
		off = pend;
	}
	return 0;
}

/**
 * refs_usn_segments() - where the records are (F-USN-004, F-USN-005)
 * @state: the checkpoint payload: First USN, Next USN, W, E
 * @size: the size of the journal stream
 * @seg: filled, in USN order
 * @nseg: their number, 0 to 2
 *
 * With W = 0 the records are at offsets First to Next. Otherwise the USNs
 * below W are at (E - W) + USN up to E, and those from W on at USN - W up
 * to Next - W. W and E are taken to be multiples of 4 KiB (pages hold
 * whole records); other values are refused.
 *
 * Return: 0, or -EINVAL for values that do not fit the stream.
 */
int refs_usn_segments(const u64 state[4], u64 size,
		      struct refs_usn_seg seg[2], u32 *nseg)
{
	u64 first = state[0], next = state[1], w = state[2], e = state[3];
	u64 from;

	*nseg = 0;
	if (first > next || e > size || w % USN_PAGE || e % USN_PAGE)
		return -EINVAL;
	if (!w) {
		if (next > size)
			return -EINVAL;
		if (first < next)
			seg[(*nseg)++] = (struct refs_usn_seg){ first, next, 0 };
		return 0;
	}
	if (next - w > size && next >= w)
		return -EINVAL;
	/* the part before W: offsets (E - W) + USN, up to E */
	if (first < w) {
		u64 top = next < w ? next : w;

		if (e < w - first)
			return -EINVAL;
		if (first < top)
			seg[(*nseg)++] = (struct refs_usn_seg){
				e - (w - first), e - (w - top), w - e };
	}
	/* from W on: offsets USN - W, up to Next - W */
	from = first > w ? first : w;
	if (from < next)
		seg[(*nseg)++] = (struct refs_usn_seg){ from - w, next - w, w };
	return 0;
}

static const struct {
	u32 bit;
	const char *name;
} reasons[] = {
	{ 0x00000001, "data_overwrite" }, { 0x00000002, "data_extend" },
	{ 0x00000004, "data_truncation" },
	{ 0x00000010, "named_data_overwrite" },
	{ 0x00000020, "named_data_extend" },
	{ 0x00000040, "named_data_truncation" },
	{ 0x00000100, "file_create" }, { 0x00000200, "file_delete" },
	{ 0x00000400, "ea_change" }, { 0x00000800, "security_change" },
	{ 0x00001000, "rename_old_name" }, { 0x00002000, "rename_new_name" },
	{ 0x00004000, "indexable_change" },
	{ 0x00008000, "basic_info_change" },
	{ 0x00010000, "hard_link_change" },
	{ 0x00020000, "compression_change" },
	{ 0x00040000, "encryption_change" },
	{ 0x00080000, "object_id_change" },
	{ 0x00100000, "reparse_point_change" },
	{ 0x00200000, "stream_change" }, { 0x00400000, "transacted_change" },
	{ 0x00800000, "integrity_change" },
	{ 0x01000000, "desired_storage_class_change" },
	{ 0x80000000, "close" },
};

/**
 * refs_usn_reasons() - the reason flags as words joined by '|'
 * @reason: USN_REASON_* flags
 * @out: destination
 * @size: its size
 *
 * Unknown bits are shown as one hex value.
 *
 * Return: the length written (without the NUL).
 */
size_t refs_usn_reasons(u32 reason, char *out, size_t size)
{
	size_t n = 0;
	u32 i, rest = reason;

	if (size)
		out[0] = 0;
	for (i = 0; i < ARRAY_SIZE(reasons) && n < size; i++) {
		if (!(reason & reasons[i].bit))
			continue;
		rest &= ~reasons[i].bit;
		n += (size_t)snprintf(out + n, size - n, "%s%s", n ? "|" : "",
				      reasons[i].name);
	}
	if (rest && n < size)
		n += (size_t)snprintf(out + n, size - n, "%s0x%x", n ? "|" : "",
				      rest);
	return n < size ? n : size ? size - 1 : 0;
}
