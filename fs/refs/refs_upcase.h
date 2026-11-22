/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_upcase.h - the volume's upcase table and name equality
 * (docs/format/namespace.md, spec 004 FR-031, FR-032).
 */
#ifndef REFS_UPCASE_H
#define REFS_UPCASE_H

#include "refs_volume.h"

/* Entries of an upcase table: one per UTF-16 code unit (F-NS-023) */
#define REFS_UPCASE_ENTRIES	0x10000

int refs_upcase_load(struct refs_volume *vol, u16 **out);
void refs_upcase_free(u16 *map);

bool refs_name_eq_exact(const u8 *a, u16 alen, const u8 *b, u16 blen);
bool refs_name_eq_nocase(const u16 *map, const u8 *a, u16 alen, const u8 *b,
			 u16 blen);

#endif /* REFS_UPCASE_H */
