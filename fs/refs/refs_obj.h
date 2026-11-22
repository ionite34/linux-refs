/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_obj.h - the object table (docs/format/objects.md, spec 003 FR-070,
 * FR-071).
 */
#ifndef REFS_OBJ_H
#define REFS_OBJ_H

#include "refs_volume.h"

/**
 * struct refs_object - an object with its own B+ tree (F-OBJ-001)
 * @id: object ID (F-OBJ-002); also the table ID of its pages (F-BTREE-008)
 * @root: reference to the root page of its tree (F-OBJ-010)
 */
struct refs_object {
	u64 id;
	struct refs_pageref root;
};

typedef int (*refs_obj_fn)(void *ctx, const struct refs_object *o);

int refs_obj_parse(const struct refs_row *row, unsigned int nlcns,
		   struct refs_object *o);
int refs_obj_lookup(struct refs_volume *vol, u64 id, struct refs_object *o);
int refs_obj_iter(struct refs_volume *vol, refs_obj_fn fn, void *ctx);
int refs_obj_schema(struct refs_volume *vol, const struct refs_object *o,
		    u32 *schema);

#endif /* REFS_OBJ_H */
