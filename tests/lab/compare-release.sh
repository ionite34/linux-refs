#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# compare-release.sh: this tree's tools against a previous release on
# every lab image: refs-info, refs-info --check and refs-ls -lR --json
# must give the same output (compared by SHA-256) and exit code, unless a
# difference is intended (then it is listed for review). The release is
# built in a temporary git worktree. Prints only the differences.
#
# Usage: compare-release.sh [--ref TAG] [--cache DIR] [--jobs N] [--quick]
#                           [--data] [--match TEXT]
#   --quick  refs-info and --check only (no full listing)
#   --data   also every file's content: refs-extract --streams of each
#            volume into a work folder on /mnt/vm, hashed (names and
#            contents) and removed
#   --match  only the images whose path contains TEXT
# Exit: 0 identical, 1 differences, 2 usage or build failure.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
ref=v1.5.0 cache=${REFS_LAB_CACHE:-$HOME/Projects/linux-refs-images/cache}
jobs=8 quick=0 data=0 match=
while [[ $# -gt 0 ]]; do
	case $1 in
	--ref) ref=${2:-}; shift ;;
	--cache) cache=${2:-}; shift ;;
	--jobs) jobs=${2:-}; shift ;;
	--quick) quick=1 ;;
	--data) data=1 ;;
	--match) match=${2:-}; shift ;;
	*) sed -n '/^# Usage:/,/^# Exit:/p' "$0" | sed 's/^# \{0,1\}//' >&2; exit 2 ;;
	esac
	shift
done
[[ -d $cache ]] || { echo "compare-release: no image cache $cache" >&2; exit 2; }
tmp=$(mktemp -d)
cleanup() { git -C "$root" worktree remove --force "$tmp/old" >/dev/null 2>&1; rm -rf "$tmp"; }
trap cleanup EXIT
git -C "$root" worktree add -q --detach "$tmp/old" "$ref" || exit 2
make -s -C "$tmp/old/userspace" -j"$(nproc)" tools >/dev/null 2>&1 ||
	{ echo "compare-release: $ref does not build" >&2; exit 2; }
make -s -C "$root/userspace" -j"$(nproc)" tools >/dev/null 2>&1 ||
	{ echo "compare-release: this tree does not build" >&2; exit 2; }
find -L "$cache" \( -name '*.vhd' -o -name '*.vhdx' -o -name '*.raw' \
	-o -name '*.img' -o -name '*.qcow2' \) -type f | grep -F -- "$match" |
	grep -v -- "^$cache/spaces/" |	# Storage Spaces members, not ReFS
	sort >"$tmp/list"
[[ -s $tmp/list ]] || { echo "compare-release: no image matches" >&2; exit 2; }
# one line per image and tool: "<image> <tool> <exit> <sha256 of stdout+stderr>"
one() {	# one BUILD IMAGE
	local b=$1 i=$2 out rc
	for t in info check ls; do
		[[ $t = ls && $quick = 1 ]] && continue
		case $t in
		info) out=$("$b/refs-info" "$i" 2>&1); rc=$? ;;
		check) out=$("$b/refs-info" --check "$i" 2>&1); rc=$? ;;
		ls) out=$("$b/refs-ls" -lR --json "$i" / 2>&1); rc=$? ;;
		esac
		# the image path is the same for both builds; hide nothing else
		printf '%s %s %d %s\n' "$i" "$t" "$rc" \
			"$(printf '%s' "$out" | sha256sum | cut -c1-16)"
	done
	if ((data)); then
		local d
		d=$(mktemp -d -p "$datadir")
		"$b/refs-extract" --streams "$i" / "$d/x" >/dev/null 2>&1
		rc=$?
		printf '%s data %d %s\n' "$i" "$rc" "$( (cd "$d/x" 2>/dev/null &&
			find . -type f -print0 | sort -z | xargs -0r sha256sum) |
			sha256sum | cut -c1-16)"
		rm -rf "$d"
	fi
}
datadir=
if ((data)); then
	datadir=$(mktemp -d -p /mnt/vm/linux-refs 2>/dev/null) ||
		{ echo "compare-release: --data needs /mnt/vm/linux-refs" >&2; exit 2; }
	trap 'cleanup; rm -rf "$datadir"' EXIT
fi
export -f one
export quick data datadir
for v in old new; do
	b=$tmp/old/userspace/build
	[[ $v = new ]] && b=$root/userspace/build
	xargs -a "$tmp/list" -P "$jobs" -I{} nice -n 19 ionice -c3 \
		bash -c 'one "$0" "$1"' "$b" {} | sort >"$tmp/res.$v"
done
n=$(wc -l <"$tmp/res.new")
# outputs that fail on both sides compare nothing: say how many
both=$(join <(awk '$3 != 0 {print $1"|"$2}' "$tmp/res.old" | sort) \
	<(awk '$3 != 0 {print $1"|"$2}' "$tmp/res.new" | sort) | wc -l)
((both)) && echo "compare-release: note: $both outputs fail on both sides (compared as failures only)"
if cmp -s "$tmp/res.old" "$tmp/res.new"; then
	echo "compare-release: $n outputs on $(wc -l <"$tmp/list") images identical to $ref"
	exit 0
fi
echo "compare-release: differences from $ref (image, tool, exit, hash):"
diff "$tmp/res.old" "$tmp/res.new" | grep '^[<>]' | head -40
echo "compare-release: $(diff "$tmp/res.old" "$tmp/res.new" | grep -c '^>') of $n outputs differ"
exit 1
