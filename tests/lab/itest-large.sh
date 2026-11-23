#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# itest-large.sh: the large lab images (cache/large, EXP-039 to EXP-041:
# 10 GiB volumes with multi-level container, object, directory and stream
# tables, a 1 GiB file, a 6 GiB sparse file, integrity and unwritten
# ranges). Per image: refs-info --check without failures or warnings, the
# whole tree of refs-ls -R --json equal to the manifest, every file and
# named stream equal to the manifest. Not part of make itest (it hashes
# about 10 GiB per image); run with "make itest-large".
#
# Usage: itest-large.sh [cache dir]
# Exit status: 0 all passed, 1 a check failed.
set -uo pipefail
B=userspace/build
cache="${1:-$HOME/Projects/linux-refs-images/cache}"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fails=0
# where refs-extract writes: REFS_EXTRACT_DIR, else the scratch SSD
xroot="${REFS_EXTRACT_DIR:-/mnt/vm/linux-refs-extract}"
# shellcheck source=tests/kernel/workvol.sh
. "$(dirname "$0")/../kernel/workvol.sh"
refs_workvol_check itest-large "$xroot"
mkdir -p "$xroot" || exit 1
# spec 007: the FUSE mount pass (REFS_FUSE= another build)
. tests/lab/fuse-lib.sh

# spec 006 SC-001: the tools find the volume without --offset; the one ReFS
# partition they would pick starts at the offset in the image's metadata
part_ok() {	# IMAGE OFFSET
	"$B/refs-ls" --partitions "$1" 2>/dev/null |
		awk -v o="$2" '/ ReFS [0-9]/ { n++; if ($2 == o) f++ }
			END { exit !(n == 1 && f == 1) }'
}
n=0

for raw in "$cache"/large/*.raw; do
	[[ -f "$raw" ]] || continue
	n=$((n + 1))
	name=$(basename "$raw" .raw)
	off=$(jq -r .partition_offset "${raw%.raw}.meta.json")
	part_ok "$raw" "$off" ||
		{ echo "itest-large: FAIL partition of $name"; fails=$((fails + 1)); }
	start=$(date +%s)
	if ! "$B/refs-info" --check --json "$raw" >"$tmp/j" \
		2>"$tmp/err" ||
		! python3 -I -c 'import json, sys
c = json.load(open(sys.argv[1]))["check"]
sys.exit(c["failures"] != 0 or c["warnings"] != 0)' "$tmp/j"; then
		echo "itest-large: FAIL refs-info --check on $name"
		fails=$((fails + 1))
	fi
	if ! "$B/refs-ls" -R --json "$raw" >"$tmp/ls.json" 2>"$tmp/err" ||
		! python3 -I tests/lab/manifest-check.py "${raw%.raw}.manifest.json" \
			"$tmp/ls.json" >"$tmp/mc"; then
		echo "itest-large: FAIL refs-ls tree of $name:"
		sed 's/^/    /' "$tmp/mc" "$tmp/err" | head -12
		fails=$((fails + 1))
	fi
	if ! python3 -I tests/lab/refs-cat-check.py "$B/refs-cat" \
		"${raw%.raw}.manifest.json" "$raw" auto --all >"$tmp/rc"; then
		echo "itest-large: FAIL data of $name:"
		sed 's/^/    /' "$tmp/rc" | head -6
		fails=$((fails + 1))
	fi
	# spec 006 SC-002: the whole volume through refs-extract, on the
	# scratch SSD (about 3 GiB written per image, holes stay holes)
	x=$(mktemp -d "$xroot/x-$name.XXXXXX")
	if ! "$B/refs-extract" --streams --driveletter D "$raw" / "$x/v" \
		>"$tmp/xo" 2>"$tmp/err" ||
		! python3 -I tests/lab/extract-check.py --driveletter D --streams \
			"${raw%.raw}.manifest.json" "$x/v" >"$tmp/xc"; then
		echo "itest-large: FAIL refs-extract of $name:"
		sed 's/^/    /' "$tmp/xc" "$tmp/err" | head -12
		fails=$((fails + 1))
	fi
	rm -rf "$x"
	# spec 007: the whole volume through the FUSE mount
	fuse_check "$raw" "${raw%.raw}.manifest.json" "$name" itest-large ||
		fails=$((fails + 1))
	echo "itest-large: $name checked in $(($(date +%s) - start)) s"
done
((n)) || { echo "itest-large: no images in $cache/large"; exit 1; }
if ((fails)); then
	echo "itest-large: $fails checks failed"
	exit 1
fi
echo "itest-large: all $n images passed"
