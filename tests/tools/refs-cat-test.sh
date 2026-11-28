#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# refs-cat-test.sh: command-line tests of refs-cat on synthetic namespace
# volumes from the test builder (spec 005 T013): arguments, exit status,
# not found, directories, files without a data attribute, stream listing.
# The data paths are tested by the refs_stream suite and, through refs-cat
# itself, on the lab images (tests/lab/itest.sh). Run by "make test".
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
	echo "refs-cat-test: FAIL: $*"
	fails=$((fails + 1))
}

# expect STATUS DESCRIPTION -- COMMAND...
expect() {
	local want=$1 what=$2
	shift 3
	"$@" >"$tmp/out" 2>"$tmp/err"
	local got=$?
	[[ $got == "$want" ]] || fail "$what: exit $got, want $want ($(head -c 200 "$tmp/err"))"
}

"$B/rb-write" 2 ns "$tmp/v.img" || { echo "refs-cat-test: rb-write failed"; exit 1; }
img="$tmp/v.img"

expect 2 "no arguments" -- "$B/refs-cat"
expect 2 "one argument" -- "$B/refs-cat" "$img"
expect 2 "two stream names" -- "$B/refs-cat" --stream a --snapshot b "$img" Readme.txt
expect 2 "--streams with --sha256" -- "$B/refs-cat" --streams --sha256 "$img" Readme.txt
expect 2 "bad offset" -- "$B/refs-cat" --offset 12x "$img" Readme.txt
expect 2 "not a volume" -- "$B/refs-cat" /dev/null Readme.txt
expect 2 "not valid UTF-8" -- "$B/refs-cat" "$img" $'\xff'
expect 1 "missing path" -- "$B/refs-cat" "$img" no-such-file
expect 1 "a directory" -- "$B/refs-cat" "$img" Docs
grep -q "is a directory" "$tmp/err" || fail "a directory: message"
# builder records carry no data attribute: refused, nothing written
expect 1 "file without data" -- "$B/refs-cat" "$img" Readme.txt
[[ ! -s $tmp/out ]] || fail "file without data: output written"
expect 1 "missing stream" -- "$B/refs-cat" --stream none "$img" Readme.txt
expect 2 "several paths without --sha256" -- "$B/refs-cat" "$img" Readme.txt Docs
# several paths with --sha256: each refused here, the status says so
expect 1 "several paths" -- "$B/refs-cat" --sha256 "$img" Readme.txt Docs
# listing: no streams on builder records, case-insensitive path lookup
expect 0 "--streams" -- "$B/refs-cat" --streams "$img" README.TXT
[[ ! -s $tmp/out ]] || fail "--streams: unexpected output"

if ((fails)); then
	echo "refs-cat-test: $fails failed"
	exit 1
fi
echo "refs-cat-test: all passed"
