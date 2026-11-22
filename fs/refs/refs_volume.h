/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_volume.h - an open ReFS volume: the only interface later features
 * use (spec 003 plan "Opening a volume").
 */
#ifndef REFS_VOLUME_H
#define REFS_VOLUME_H

#include "refs_btree.h"
#include "refs_ckpt.h"
#include "refs_cont.h"

/**
 * struct refs_open_opts - options for refs_volume_open()
 * @force_version: accept a 3.x version outside 3.4 to 3.14 (logged)
 * @nocsum: do not compare data checksums (integrity streams) for
 *	recovery; metadata checksums stay on (spec 009 clarification 3)
 */
struct refs_open_opts {
	bool force_version;
	bool nocsum;
};

/**
 * struct refs_volume - an open volume
 * @dev: the device (not owned; must outlive the volume)
 * @vbr: VBR values and geometry
 * @sb: the superblock copy in use
 * @ck: the checkpoint copy in use
 * @pc: what page reading needs
 * @cmap: the container table
 * @cont_copy: 0 when root 7 was used, 1 for root 8
 * @objtab: the object table and its second copy (roots 0 and 5)
 * @compress_signs: signs of compression found at open (F-FEAT-029):
 *	REFS_VOL_SIGN_ROOT10, REFS_VOL_SIGN_COUNT; logged, never fatal
 * @nocsum: data checksums are not compared (refs_open_opts)
 */
struct refs_volume {
	struct refs_dev *dev;
	struct refs_vbr vbr;
	struct refs_supb sb;
	struct refs_ckpt ck;
	struct refs_pctx pc;
	struct refs_cmap cmap;
	int cont_copy;
	struct refs_tree_pair objtab;
	unsigned int compress_signs;
	bool nocsum;
};

#define REFS_VOL_SIGN_ROOT10	0x1	/* global root 10 holds rows */
#define REFS_VOL_SIGN_COUNT	0x2	/* compressed-container count != 0 */

int refs_volume_open(struct refs_dev *dev, const struct refs_open_opts *opts,
		     struct refs_volume **out);
void refs_volume_close(struct refs_volume *vol);

#endif /* REFS_VOLUME_H */
