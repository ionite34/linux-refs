// SPDX-License-Identifier: GPL-2.0-only
/*
 * refs_name.c - names between UTF-16LE as stored and UTF-8: the escaped
 * display form every front end shows (spec 004 FR-060), its inverse
 * (spec 007), and UTF-8 input. Plain code on the shim, shared by the
 * tools, the FUSE driver and the kernel driver (spec 008 T001).
 */
#include "refs_name.h"
#include "refs_le.h"
#include "refs_util.h"

static void put16(u8 *p, u16 v)
{
	p[0] = v;
	p[1] = v >> 8;
}

/**
 * refs_utf8_to_utf16() - convert UTF-8 to UTF-16LE
 * @s: UTF-8 bytes
 * @len: number of bytes
 * @out: UTF-16LE output, room for @max_units code units
 * @max_units: room in @out
 * @units: number of code units written
 *
 * Invalid UTF-8 is refused: bytes that do not start or continue a sequence,
 * truncated and overlong sequences, encoded surrogates and values above
 * U+10FFFF. Characters above U+FFFF become surrogate pairs.
 *
 * Return: 0, -EILSEQ for invalid UTF-8, or -ENAMETOOLONG when @out is too
 * small.
 */
int refs_utf8_to_utf16(const char *s, size_t len, u8 *out, size_t max_units,
		       size_t *units)
{
	const unsigned char *p = (const unsigned char *)s;
	size_t i = 0, n = 0;

	while (i < len) {
		u32 c = p[i], min;
		int extra, k;

		if (c < 0x80) {
			extra = 0;
			min = 0;
		} else if ((c & 0xE0) == 0xC0) {
			extra = 1;
			c &= 0x1F;
			min = 0x80;
		} else if ((c & 0xF0) == 0xE0) {
			extra = 2;
			c &= 0x0F;
			min = 0x800;
		} else if ((c & 0xF8) == 0xF0) {
			extra = 3;
			c &= 0x07;
			min = 0x10000;
		} else {
			return -EILSEQ;
		}
		for (k = 1; k <= extra; k++) {
			if (i + k >= len || (p[i + k] & 0xC0) != 0x80)
				return -EILSEQ;
			c = (c << 6) | (p[i + k] & 0x3F);
		}
		if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
			return -EILSEQ;
		i += extra + 1;
		if (c >= 0x10000) {
			if (n + 2 > max_units)
				return -ENAMETOOLONG;
			c -= 0x10000;
			put16(out + 2 * n++, 0xD800 | (c >> 10));
			put16(out + 2 * n++, 0xDC00 | (c & 0x3FF));
		} else {
			if (n + 1 > max_units)
				return -ENAMETOOLONG;
			put16(out + 2 * n++, c);
		}
	}
	*units = n;
	return 0;
}

/* Append @blen bytes of @b to @out where they fit; always count them */
static void emit(char *out, size_t size, size_t *n, const char *b, size_t blen)
{
	size_t i;

	for (i = 0; i < blen; i++, (*n)++)
		if (*n + 1 < size)
			out[*n] = b[i];
}

/**
 * refs_utf16_to_display() - convert UTF-16LE to UTF-8 for display
 * @in: UTF-16LE code units
 * @units: their number
 * @out: output buffer, always NUL-terminated when @size > 0
 * @size: its size in bytes
 *
 * Valid UTF-16 becomes UTF-8. A code unit that is not part of valid UTF-16
 * (an unpaired surrogate) is written as the escape \uXXXX (lower-case hex),
 * and a backslash as \\, so the output is unambiguous and nothing is lost
 * (spec 004 FR-060).
 *
 * Return: the length of the full output in bytes (without the NUL); the
 * output was truncated when this is >= @size.
 */
size_t refs_utf16_to_display(const u8 *in, size_t units, char *out,
			     size_t size)
{
	static const char hex[] = "0123456789abcdef";
	size_t i, n = 0;

	for (i = 0; i < units; i++) {
		u32 c = refs_le16(in + 2 * i);
		char b[6];

		if (c >= 0xD800 && c <= 0xDBFF && i + 1 < units) {
			u32 d = refs_le16(in + 2 * (i + 1));

			if (d >= 0xDC00 && d <= 0xDFFF) {
				c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
				i++;
			}
		}
		if (c >= 0xD800 && c <= 0xDFFF) {
			b[0] = '\\';
			b[1] = 'u';
			b[2] = hex[c >> 12];
			b[3] = hex[(c >> 8) & 0xF];
			b[4] = hex[(c >> 4) & 0xF];
			b[5] = hex[c & 0xF];
			emit(out, size, &n, b, 6);
		} else if (c == '\\') {
			emit(out, size, &n, "\\\\", 2);
		} else if (c < 0x80) {
			b[0] = c;
			emit(out, size, &n, b, 1);
		} else if (c < 0x800) {
			b[0] = 0xC0 | (c >> 6);
			b[1] = 0x80 | (c & 0x3F);
			emit(out, size, &n, b, 2);
		} else if (c < 0x10000) {
			b[0] = 0xE0 | (c >> 12);
			b[1] = 0x80 | ((c >> 6) & 0x3F);
			b[2] = 0x80 | (c & 0x3F);
			emit(out, size, &n, b, 3);
		} else {
			b[0] = 0xF0 | (c >> 18);
			b[1] = 0x80 | ((c >> 12) & 0x3F);
			b[2] = 0x80 | ((c >> 6) & 0x3F);
			b[3] = 0x80 | (c & 0x3F);
			emit(out, size, &n, b, 4);
		}
	}
	if (size)
		out[n < size ? n : size - 1] = 0;
	return n;
}

static int hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

/**
 * refs_display_to_utf16() - the stored code units of a display-form name
 * @s: a name as refs_utf16_to_display() shows it
 * @len: its length in bytes
 * @out: UTF-16LE output, room for @max_units code units
 * @max_units: room in @out
 * @units: number of code units written
 *
 * The inverse of refs_utf16_to_display() (spec 007, plan "Names"): "\\"
 * is a backslash, "\u" and four lower-case hex digits an unpaired
 * surrogate, everything else UTF-8. Only the exact form the display
 * conversion produces is accepted, so every stored name has one spelling.
 *
 * Return: 0, -EILSEQ for anything not in display form, or -ENAMETOOLONG.
 */
int refs_display_to_utf16(const char *s, size_t len, u8 *out,
			  size_t max_units, size_t *units)
{
	size_t i = 0, n = 0, k;
	char *check;
	int ret = 0;

	*units = 0;
	while (i < len) {
		size_t j = i, got = 0;
		u32 c;

		if (s[i] != '\\') {
			while (j < len && s[j] != '\\')
				j++;
			ret = refs_utf8_to_utf16(s + i, j - i, out + 2 * n,
						 max_units - n, &got);
			if (ret)
				return ret;
			n += got;
			i = j;
			continue;
		}
		if (i + 1 < len && s[i + 1] == '\\') {
			c = '\\';
			i += 2;
		} else if (i + 5 < len && s[i + 1] == 'u') {
			c = 0;
			for (k = 2; k < 6; k++) {
				int h = hexval(s[i + k]);

				if (h < 0)
					return -EILSEQ;
				c = c << 4 | h;
			}
			if (c < 0xD800 || c > 0xDFFF)
				return -EILSEQ;
			i += 6;
		} else {
			return -EILSEQ;
		}
		if (n >= max_units)
			return -ENAMETOOLONG;
		out[2 * n] = c & 0xff;
		out[2 * n + 1] = c >> 8;
		n++;
	}
	/* one spelling only: the result must show as exactly @s */
	check = refs_zalloc(len + 1);
	if (!check)
		return -ENOMEM;
	if (refs_utf16_to_display(out, n, check, len + 1) != len ||
	    memcmp(check, s, len))
		ret = -EILSEQ;
	refs_free(check);
	if (!ret)
		*units = n;
	return ret;
}

/**
 * refs_display_next() - the next character of a display-form name
 * @s: the name in display form (refs_utf16_to_display())
 * @len: its length in bytes
 * @pos: position in @s, advanced past the character
 * @cp: set to the character: a code point, an escaped surrogate
 *	("\\uXXXX", lower-case hex), a backslash ("\\\\"), or with bit 31 set
 *	a byte of anything else (not valid UTF-8, an overlong or surrogate
 *	encoding, another escape), so such names still compare and hash
 *	consistently but never equal a name in display form
 *
 * Allocates nothing and never sleeps: the kernel driver compares and
 * hashes names with it during path walk (spec 008 T007).
 *
 * Return: true while a character was read, false at the end.
 */
bool refs_display_next(const char *s, size_t len, size_t *pos, u32 *cp)
{
	const u8 *p = (const u8 *)s + *pos;
	size_t left = len - *pos, n, i;
	u32 c;

	if (*pos >= len)
		return false;
	if (p[0] == '\\' && left >= 2 && p[1] == '\\') {
		*cp = '\\';
		*pos += 2;
		return true;
	}
	if (p[0] == '\\' && left >= 6 && p[1] == 'u') {
		c = 0;
		for (i = 2; i < 6; i++) {
			u8 h = p[i];

			if (h >= '0' && h <= '9')
				c = c << 4 | (h - '0');
			else if (h >= 'a' && h <= 'f')
				c = c << 4 | (h - 'a' + 10);
			else
				break;
		}
		/* only what the display form produces: surrogates (finding 16) */
		if (i == 6 && c >= 0xD800 && c <= 0xDFFF) {
			*cp = c;
			*pos += 6;
			return true;
		}
		*cp = 0x80000000U | p[0];
		*pos += 1;
		return true;
	}
	if (p[0] == '\\') {		/* a lone backslash: never displayed */
		*cp = 0x80000000U | p[0];
		*pos += 1;
		return true;
	}
	if (p[0] < 0x80) {
		*cp = p[0];
		*pos += 1;
		return true;
	}
	n = p[0] >= 0xF0 ? 4 : p[0] >= 0xE0 ? 3 : p[0] >= 0xC0 ? 2 : 0;
	c = n == 4 ? p[0] & 0x07 : n == 3 ? p[0] & 0x0F : p[0] & 0x1F;
	for (i = 1; n && i < n; i++) {
		if (i >= left || (p[i] & 0xC0) != 0x80) {
			n = 0;
			break;
		}
		c = c << 6 | (p[i] & 0x3F);
	}
	/*
	 * Only the shortest form, and no surrogate or value past U+10FFFF:
	 * lookup accepts nothing else (refs_display_to_utf16(), finding 16)
	 */
	if (!n || p[0] > 0xF4 || (n == 2 && c < 0x80) ||
	    (n == 3 && (c < 0x800 || (c >= 0xD800 && c <= 0xDFFF))) ||
	    (n == 4 && (c < 0x10000 || c > 0x10FFFF))) {
		*cp = 0x80000000U | p[0];
		*pos += 1;
		return true;
	}
	*cp = c;
	*pos += n;
	return true;
}
