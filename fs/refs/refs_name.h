/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * refs_name.h - names between UTF-16LE as stored and UTF-8 (the escaped
 * display form and its inverse); shared by every front end.
 */
#ifndef REFS_NAME_H
#define REFS_NAME_H

#include "refs_shim.h"

int refs_utf8_to_utf16(const char *s, size_t len, u8 *out, size_t max_units,
		       size_t *units);
size_t refs_utf16_to_display(const u8 *in, size_t units, char *out,
			     size_t size);
int refs_display_to_utf16(const char *s, size_t len, u8 *out,
			  size_t max_units, size_t *units);
bool refs_display_next(const char *s, size_t len, size_t *pos, u32 *cp);

#endif /* REFS_NAME_H */
