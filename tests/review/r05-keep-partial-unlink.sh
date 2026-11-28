#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Review R5 (1.5.1): refs-extract --keep-partial where renameat2 is not
# supported (EINVAL), the hard link succeeds, but removing the original
# name fails (EBUSY, through LD_PRELOAD). The partial must not be "kept"
# under two names: no NAME.partial left, and the message must say that
# the incomplete file was NOT removed. Needs the lab image cache.
# Usage: r05-keep-partial-unlink.sh [BUILD_DIR]
# Exit: 0 clean, 1 a difference, 77 no cc, python3 or lab image.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
b=${1:-$root/userspace/build/test}
img=${REFS_LAB_CACHE:-$HOME/Projects/linux-refs-images/cache}/refs-3.14/features_c4k_26100.33650
command -v cc >/dev/null && command -v python3 >/dev/null || exit 77
[[ -r $img.vhd && -r $img.manifest.json && -x $b/refs-extract ]] || exit 77
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
cat >"$tmp/p.c" <<'EOC'
#define _GNU_SOURCE
#include <dlfcn.h>
#include <errno.h>
#include <string.h>
int renameat2(int a, const char *b, int c, const char *d, unsigned int f)
{
	(void)a; (void)b; (void)c; (void)d; (void)f;
	errno = EINVAL;
	return -1;
}
int unlinkat(int dfd, const char *name, int flags)
{
	static int (*real)(int, const char *, int);
	size_t n = strlen(name);

	if (n < 8 || strcmp(name + n - 8, ".partial")) {
		errno = EBUSY;
		return -1;
	}
	if (!real)
		real = (int (*)(int, const char *, int))dlsym(RTLD_NEXT, "unlinkat");
	return real(dfd, name, flags);
}
EOC
cc -shared -fPIC -o "$tmp/p.so" "$tmp/p.c" -ldl || exit 77
path=$(python3 -I "$root/tests/lab/extract-damage.py" --copy-only \
	"$b/refs-cat" "$b/refs-extract" "$img.vhd" "$img.manifest.json" "$tmp") ||
	{ echo "r05: no damaged copy"; exit 1; }
path=$(echo "$path" | tail -1)
LD_PRELOAD="$tmp/p.so" "$b/refs-extract" --keep-partial "$tmp/damaged.img" / \
	"$tmp/x" >/dev/null 2>"$tmp/err"
rc=0
grep -q "^refs-extract: $path: offset .*NOT removed" "$tmp/err" ||
	{ echo "r05: no 'NOT removed' message:"; grep ': offset ' "$tmp/err" | head -2; rc=1; }
[[ -e $tmp/x/$path.partial ]] && { echo "r05: $path.partial left behind"; rc=1; }
grep -q "^refs-extract: $path: offset .*kept as .partial" "$tmp/err" &&
	{ echo "r05: still says kept as .partial"; rc=1; }
((rc)) || echo "r05: unlink failure reported, no second name left"
exit $rc
