#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Review F1 (1.5.1): the FILETIME to timespec conversions of refs-fuse and
# refs-extract, built from the sources under UBSan and run on edge values
# (INT64_MIN from the epoch and above it, just before and after 1970, 0
# and ~0): no undefined behaviour, tv_nsec in range, floor semantics.
# Exit: 0 clean, 1 a difference, 77 no cc with UBSan or no python3.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
command -v cc >/dev/null && command -v python3 >/dev/null || exit 77
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
rc=0
for src in userspace/fuse/refs-fuse.c:ft_ts userspace/tools/refs-extract.c:filetime_ts; do
	f=${src%%:*} fn=${src##*:}
	python3 -I - "$root/$f" "$fn" "$tmp/p.c" <<'PY' || exit 1
import sys
src, fn, out = sys.argv[1:]
s = open(src).read()
a = s.index("static void %s(" % fn)
b = s.index("\n}\n", a) + 3
body = s[a:b].replace("static void %s(" % fn, "static void conv(")
open(out, "w").write(r'''#include <stdint.h>
#include <stdio.h>
#include <time.h>
typedef uint64_t u64;
typedef int64_t s64;
#define FILETIME_UNIX 116444736000000000ULL
''' + body + r'''
int main(void)
{
	const u64 base = FILETIME_UNIX;
	u64 v[] = { base + (u64)INT64_MIN, base + (u64)INT64_MIN + 5,
		    base + (u64)INT64_MIN + 9999999, base - 1, base,
		    base + 10000001, 0, ~0ULL };
	int bad = 0;

	for (unsigned int i = 0; i < sizeof(v) / sizeof(v[0]); i++) {
		struct timespec t;
		s64 d = (s64)(v[i] - base);

		conv(v[i], &t);
		/* floor: t.tv_sec * 10^7 + tv_nsec / 100 == d, 0 <= tv_nsec < 10^9 */
		if (t.tv_nsec < 0 || t.tv_nsec >= 1000000000 ||
		    (s64)((u64)t.tv_sec * 10000000u + (u64)(t.tv_nsec / 100)) != d) {
			printf("value %llu: %lld.%09ld\n", (unsigned long long)v[i],
			       (long long)t.tv_sec, t.tv_nsec);
			bad = 1;
		}
	}
	return bad;
}
''')
PY
	cc -O1 -g -fsanitize=undefined -fno-sanitize-recover=all \
		-o "$tmp/p" "$tmp/p.c" 2>"$tmp/cc" || { cat "$tmp/cc"; exit 77; }
	if "$tmp/p"; then
		echo "f1: $fn: clean"
	else
		echo "f1: $fn: FAILED"
		rc=1
	fi
done
exit $rc
