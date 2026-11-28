#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# refs-info-test.sh: tests of the refs-info tool on synthetic volumes from
# the test builder (spec 003 T016, T017). Run by "make test".
# Exit status: 0 all passed, 1 a test failed.

set -u
# synthetic volumes have small containers (refs_vbr_any_container_size;
# honoured by the test build only, -DREFS_TEST_HOOKS)
export REFS_TEST_ANY_CONTAINER_SIZE=1
B="${1:-userspace/build/test}"	# the test build (make test)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fails=0

fail() {
	echo "refs-info-test: FAIL: $*"
	fails=$((fails + 1))
}

# expect LAYOUT MODE EXIT FAILURES WARNINGS
expect() {
	"$B/rb-write" "$1" "$2" "$tmp/v.img" || { fail "rb-write $1 $2"; return; }
	"$B/refs-info" --check "$tmp/v.img" >"$tmp/out" 2>/dev/null
	local e=$?
	local r
	r=$(sed -n 's/^  Result: *\([0-9]*\) failures, \([0-9]*\) warnings$/\1 \2/p' "$tmp/out")
	[[ $e == "$3" && $r == "$4 $5" ]] ||
		fail "layout $1 $2: exit $e, result '$r', expected exit $3, '$4 $5'"
}

for l in 0 1 2 3 4 5 6 7; do	# 6, 7: 3.1 (spec 011)
	expect "$l" ok 0 0 0
	expect "$l" bad-objtree 1 1 0
	expect "$l" pair-differ 0 0 1
	expect "$l" bad-objtab 1 1 1
	expect "$l" bad-supb 0 0 1
	expect "$l" ns 0 0 0
	# a backup VBR left behind by an in-place upgrade is no warning, with
	# flag 0x80 (F-VBR-026, F-VBR-031) or without it (F-VBR-036); one of a
	# newer version than the volume is
	expect "$l" vbr-upgraded 0 0 0
	expect "$l" vbr-older 0 0 0
	expect "$l" vbr-newer 0 0 1
	# JSON output is valid and carries the same values
	"$B/rb-write" "$l" ok "$tmp/v.img"
	"$B/refs-info" --check --json "$tmp/v.img" >"$tmp/j" &&
		python3 -I -m json.tool "$tmp/j" >/dev/null || fail "layout $l: JSON"
	# the 3.1 container size note only where the default was used (spec
	# 011 FR-004; builder volumes have a container size field)
	grep -q container_size_default "$tmp/j" &&
		fail "layout $l: container_size_default without the 3.1 default"
	"$B/refs-info" "$tmp/v.img" | grep -q 'ReFS 3.1 default' &&
		fail "layout $l: 3.1 default note without the default"
done

# --offset: a volume behind 1 MiB of zeros
"$B/rb-write" 2 ok "$tmp/v.img" 1048576
"$B/refs-info" --offset 1048576 --check "$tmp/v.img" >/dev/null ||
	fail "--offset"
"$B/refs-info" "$tmp/v.img" >/dev/null 2>&1
[[ $? == 2 ]] || fail "volume behind zeros without --offset"

# not ReFS, bad arguments
head -c 2097152 /dev/zero >"$tmp/z.img"
"$B/refs-info" "$tmp/z.img" >/dev/null 2>&1
[[ $? == 2 ]] || fail "zeros"
"$B/refs-info" --offset 99999999999 "$tmp/z.img" >/dev/null 2>&1
[[ $? == 2 ]] || fail "offset outside the file"
"$B/refs-info" >/dev/null 2>&1
[[ $? == 2 ]] || fail "usage"

if ((fails)); then
	echo "refs-info-test: $fails failed"
	exit 1
fi
echo "refs-info-test: all passed"
