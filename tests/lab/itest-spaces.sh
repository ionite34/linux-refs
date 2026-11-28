#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# itest-spaces.sh: ReFS on Storage Spaces (spec 019 T001). For every lab
# pool of linux-storage-spaces (and the degraded and replaced pools also
# with their stale member), the space is served by its sspaces-export over
# nbd and copied with qemu-img into a sparse image (the nbd path end to
# end, rootless); the ReFS volume on it then goes through every userspace
# front end of linux-refs with the checks of itest.sh: refs-info --check,
# the tree (refs-ls) and every file (refs-cat) against the pool's
# manifest, refs-extract of the whole tree, and a refs-fuse mount.
# linux-refs keeps no Storage Spaces code: it reads what is served.
#
# Usage: tests/lab/itest-spaces.sh [POOL...]
#   SSPACES_DIR    the linux-storage-spaces checkout, its tools built
#                  (default ~/Projects/linux-storage-spaces)
#   SSPACES_CACHE  its lab cache (default /mnt/vm/linux-storage-spaces/cache)
#   KEEP_IMAGES=1  keep the exported images in $work (for spec 019 T002)
set -u
cd "$(dirname "$0")/../.." || exit 1
B=${B:-userspace/build}
ss=${SSPACES_DIR:-$HOME/Projects/linux-storage-spaces}
dir=${SSPACES_CACHE:-/mnt/vm/linux-storage-spaces/cache}/spaces
work=${SSPACES_WORK:-/mnt/vm/linux-storage-spaces/work}/refs
sock=$(mktemp -u "${XDG_RUNTIME_DIR:-/tmp}/refs-spaces-XXXXXX.sock")
tmp=$(mktemp -d)
trap 'rm -rf "$tmp" "$sock"' EXIT
mkdir -p "$work"
# shellcheck source=tests/lab/fuse-lib.sh
. tests/lab/fuse-lib.sh
fails=0 pass=0

for t in "$ss/build/sspaces-export" "$B/refs-info" qemu-img; do
	command -v "$t" >/dev/null ||
		{ echo "itest-spaces: $t is missing" >&2; exit 2; }
done

extract_ok() {	# IMAGE MANIFEST NAME
	local x="$tmp/x-$3"
	if ! "$B/refs-extract" --streams --driveletter D "$1" / "$x" \
		>"$tmp/xo" 2>"$tmp/err" ||
		! python3 -I tests/lab/extract-check.py --driveletter D --streams \
			"$2" "$x" >"$tmp/xc"; then
		echo "itest-spaces: FAIL refs-extract of $3:"
		sed 's/^/    /' "$tmp/xc" "$tmp/err" | head -12
		fails=$((fails + 1))
	fi
	rm -rf "$x"
}

# the ReFS volume on IMAGE through every userspace front end
check_image() {	# IMAGE MANIFEST NAME
	local img=$1 man=$2 name=$3 before=$fails

	if ! "$B/refs-info" --check --json "$img" >"$tmp/j" 2>"$tmp/err" ||
		! python3 -I -c 'import json, sys
c = json.load(open(sys.argv[1]))["check"]
sys.exit(c["failures"] != 0 or c["warnings"] != 0)' "$tmp/j"; then
		echo "itest-spaces: FAIL refs-info --check on $name"
		sed 's/^/    /' "$tmp/err" | head -4
		fails=$((fails + 1))
	fi
	if ! "$B/refs-ls" -R --json "$img" >"$tmp/ls.json" 2>"$tmp/err" ||
		! python3 -I tests/lab/manifest-check.py "$man" "$tmp/ls.json" \
			>"$tmp/mc"; then
		echo "itest-spaces: FAIL refs-ls tree of $name:"
		sed 's/^/    /' "$tmp/mc" "$tmp/err" | head -8
		fails=$((fails + 1))
	fi
	if ! python3 -I tests/lab/refs-cat-check.py "$B/refs-cat" "$man" \
		"$img" auto --all >"$tmp/rc"; then
		echo "itest-spaces: FAIL data of $name:"
		sed 's/^/    /' "$tmp/rc" | head -6
		fails=$((fails + 1))
	fi
	extract_ok "$img" "$man" "$name"
	fuse_check "$img" "$man" "$name" itest-spaces || fails=$((fails + 1))
	if [ "$fails" = "$before" ]; then
		echo "ok   $name"
		pass=$((pass + 1))
	fi
}

# serve the space over nbd and copy it; then check the copy
one() {	# NAME MANIFEST DISKS...
	local name=$1 man=$2 img=$work/$1.img
	shift 2
	rm -f "$img" "$sock"
	"$ss/build/sspaces-export" --socket "$sock" --once "$@" \
		2>"$tmp/export.err" &
	local pid=$! i
	for i in $(seq 20); do [ -S "$sock" ] && break; sleep 0.5; done
	if ! [ -S "$sock" ]; then
		# refused by design too: a mirror's dirty regions after a power
		# cut (POOL-030) and a pool with two spaces (POOL-032, needs
		# --space)
		if grep -q "(Q-0\|outside the facts\|dirty regions; its copies may differ\|choose one with --space" "$tmp/export.err"; then
			echo "skip $name: refused by sspaces-export: $(head -1 "$tmp/export.err")"
		else
			echo "itest-spaces: FAIL $name: no export: $(head -2 "$tmp/export.err")"
			fails=$((fails + 1))
		fi
		wait "$pid" 2>/dev/null
		return
	fi
	if ! qemu-img convert -f raw -O raw "nbd+unix:///?socket=$sock" \
		"$img" 2>"$tmp/qemu.err"; then
		echo "itest-spaces: FAIL $name: qemu-img: $(head -2 "$tmp/qemu.err")"
		fails=$((fails + 1))
		kill "$pid" 2>/dev/null
		wait "$pid" 2>/dev/null
		return
	fi
	wait "$pid"
	check_image "$img" "$man" "$name"
	[ -n "${KEEP_IMAGES:-}" ] || rm -f "$img"
}

pools=("$@")
[ ${#pools[@]} -eq 0 ] && pools=("$dir"/pool[0-9][0-9][0-9])
for p in "${pools[@]}"; do
	[ -d "$p" ] || p=$dir/$p
	n=${p##*/}
	disks=("$p"/disk*.raw)
	stale=("$p"/stale-disk*.raw)
	one "$n" "$p/manifest.json" "${disks[@]}"
	[ -e "${stale[0]}" ] &&
		one "$n-stale" "$p/manifest.json" "${disks[@]}" "${stale[@]}"
done
echo "itest-spaces: $pass passed, $fails failures"
[ "$fails" -eq 0 ]
