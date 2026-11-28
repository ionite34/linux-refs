#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# refs-ls-test.sh: tests of refs-ls on synthetic namespace volumes from the
# test builder (spec 004 T011). Run by "make test".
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
	echo "refs-ls-test: FAIL: $*"
	fails=$((fails + 1))
}

for l in 0 1 2 3 4 5 6 7; do	# 6, 7: 3.1 (spec 011)
	"$B/rb-write" "$l" ns "$tmp/v.img" || { fail "rb-write $l"; continue; }
	ls=$("$B/refs-ls" "$tmp/v.img") || fail "layout $l: root listing"
	for n in Readme.txt 'café.txt' Docs Many Case; do
		grep -qxF "$n" <<<"$ls" || fail "layout $l: root lacks $n"
	done
	# the hard-linked file exists from 3.7 on (layouts 1, 2, 4, 5)
	# no hard links on 3.4 (layouts 0, 3) and 3.1 (6, 7; F-V31-010)
	links=$( [[ $l == 0 || $l == 3 || $l == 6 || $l == 7 ]] && echo 0 || echo 1 )
	[[ $(grep -cxF hl-c.bin <<<"$ls") == "$links" ]] ||
		fail "layout $l: hl-c.bin"
	# -R: every entry once (root 6 + 1 link, Docs 3 + 2 links, Many 100,
	# Case 4, the system directory 0x520 is not under the root)
	want=$((6 + 3 + 100 + 4 + 3 * links))
	n=$("$B/refs-ls" -R "$tmp/v.img" | wc -l)
	[[ $n == "$want" ]] || fail "layout $l: -R gave $n lines, want $want"
	# -l: size and link count of one file, found in another case
	line=$("$B/refs-ls" -l "$tmp/v.img" /DOCS/B.txt) ||
		fail "layout $l: lookup in another case"
	[[ $line == *" B.TXT" && $line == "file"*" 300 "* ]] ||
		fail "layout $l: -l line '$line'"
	# spec 006 FR-030: attribute letters (or -), the streams column
	[[ $line =~ ^file\ +300\ [0-9T:.-]+Z\ [RHSATOIXPUFLE+0-9a-fx-]+\ +[s-]\ links=1\  ]] ||
		fail "layout $l: -l columns '$line'"
	if ((links)); then
		line=$("$B/refs-ls" -l "$tmp/v.img" /docs/HL-A.BIN)
		[[ $line == *"links=3"*" hl-a.bin" ]] ||
			fail "layout $l: hard link '$line'"
	fi
	# --json is valid and complete
	"$B/refs-ls" -R --json "$tmp/v.img" >"$tmp/j" &&
		python3 -I -c 'import json,sys; d=json.load(open(sys.argv[1])); sys.exit(len(d) != int(sys.argv[2]) or any("attributes_text" not in e or e.get("streams") != [] for e in d))' \
			"$tmp/j" "$want" || fail "layout $l: JSON"
	# a missing path: exit 1
	"$B/refs-ls" "$tmp/v.img" /Docs/nope >/dev/null 2>&1
	[[ $? == 1 ]] || fail "layout $l: missing path"
	"$B/refs-ls" "$tmp/v.img" /Readme.txt/x >/dev/null 2>&1
	[[ $? == 1 ]] || fail "layout $l: file as a directory"
done

# a damaged record: exit 1, the rest of the listing is still printed
"$B/rb-write" 2 ns-badrec "$tmp/v.img"
out=$("$B/refs-ls" "$tmp/v.img" /Docs 2>/dev/null)
e=$?
[[ $e == 1 ]] || fail "damaged record: exit $e"
grep -qxF B.TXT <<<"$out" || fail "damaged record: listing stopped"

# not ReFS, usage
head -c 1048576 /dev/zero >"$tmp/z.img"
"$B/refs-ls" "$tmp/z.img" >/dev/null 2>&1
[[ $? == 2 ]] || fail "zeros"
"$B/refs-ls" >/dev/null 2>&1
[[ $? == 2 ]] || fail "usage"

if ((fails)); then
	echo "refs-ls-test: $fails failed"
	exit 1
fi
echo "refs-ls-test: all passed"
