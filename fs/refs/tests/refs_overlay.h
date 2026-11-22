/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_overlay.h - test-only overlay device: a read-only device over another
 * one whose reads see a list of byte patches. The base device is never
 * written (spec 003 FR-092, FR-094). Used by the damage tests on synthetic
 * volumes and lab images and by the open-and-walk fuzz harness.
 */
#ifndef REFS_TEST_OVERLAY_H
#define REFS_TEST_OVERLAY_H

#include "../refs_shim.h"

int refs_overlay_create(struct refs_dev *base, struct refs_dev **out);
int refs_overlay_patch(struct refs_dev *ov, u64 off, const void *data,
		       size_t len);

/* Checksum to recompute after an edit made by rb_overlay_edit() */
enum rb_fix {
	RB_FIX_NONE,	/* leave the damage visible to the checksum */
	RB_FIX_VBR,	/* VBR checksum (F-VBR-019) */
	RB_FIX_SUPB,	/* superblock self checksum (F-CSUM-013) */
	RB_FIX_CKPT,	/* checkpoint self checksum (F-CSUM-013) */
};

int rb_overlay_flip(struct refs_dev *ov, u64 off, u8 mask);
int rb_overlay_edit(struct refs_dev *ov, u64 off, size_t len,
		    void (*edit)(u8 *buf, void *ctx), void *ctx,
		    enum rb_fix fix);

#endif /* REFS_TEST_OVERLAY_H */
