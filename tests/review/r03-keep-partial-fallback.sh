#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Review N2 and R3 (1.5.1): refs-extract --keep-partial on a file system
# or sandbox without renameat2(RENAME_NOREPLACE). renameat2 is made to
# fail with EINVAL (the flag unsupported) and with ENOSYS (the call
# missing: seccomp, gVisor, WSL1) through LD_PRELOAD; the lab damage test
# must still find NAME.partial kept. Needs the lab image cache.
# Usage: r03-keep-partial-fallback.sh [BUILD_DIR]
# Exit: 0 clean, 1 a difference, 77 no cc, python3 or lab image.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
b=${1:-$root/userspace/build/test}
img=${REFS_LAB_CACHE:-$HOME/Projects/linux-refs-images/cache}/refs-3.14/features_c4k_26100.33650
command -v cc >/dev/null && command -v python3 >/dev/null || exit 77
[[ -r $img.vhd && -r $img.manifest.json && -x $b/refs-extract ]] || exit 77
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
rc=0
for e in EINVAL ENOSYS; do
	cat >"$tmp/no.c" <<EOC
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
int renameat2(int a, const char *b, int c, const char *d, unsigned int f)
{
	(void)a; (void)b; (void)c; (void)d; (void)f;
	int fd = open(getenv("R03_HIT"), O_WRONLY | O_CREAT | O_APPEND, 0600);

	if (fd >= 0)
		close(fd);	/* proof that the shim was called */
	errno = $e;
	return -1;
}
EOC
	cc -shared -fPIC -o "$tmp/no.so" "$tmp/no.c" || exit 77
	rm -rf "$tmp/w" "$tmp/hit"
	mkdir "$tmp/w"
	if R03_HIT="$tmp/hit" LD_PRELOAD="$tmp/no.so" python3 -I "$root/tests/lab/extract-damage.py" \
		"$b/refs-cat" "$b/refs-extract" "$img.vhd" "$img.manifest.json" \
		"$tmp/w" >"$tmp/out" 2>&1; then
		if [[ -e $tmp/hit ]]; then
			echo "r03: renameat2 $e: partial kept"
		else
			echo "r03: renameat2 $e: the shim was never called"
			rc=1
		fi
	else
		echo "r03: renameat2 $e: FAILED"
		tail -3 "$tmp/out"
		rc=1
	fi
done
exit $rc
