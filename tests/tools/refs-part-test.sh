#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# refs-part-test.sh: the tools on disk images (spec 006 T004, FR-010,
# FR-011, FR-040): builder volumes wrapped by mkdisk.py in GPT and MBR
# disks, 4096-byte sectors, fixed and dynamic VHDs, damaged tables, two
# ReFS partitions; --partitions, --partition, --offset, --help, --version.
# Run by "make test".
# Exit status: 0 all passed, 1 a test failed.

set -u
# synthetic volumes have small containers (refs_vbr_any_container_size;
# honoured by the test build only, -DREFS_TEST_HOOKS)
export REFS_TEST_ANY_CONTAINER_SIZE=1
B="${1:-userspace/build/test}"	# the test build (make test)
T=tests/tools
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fails=0

fail() {
	echo "refs-part-test: FAIL: $*"
	fails=$((fails + 1))
}

mk() {	# OUT mkdisk options...
	local out=$1
	shift
	python3 -I "$T/mkdisk.py" "$@" "$tmp/$out" || fail "mkdisk $out"
}

# expect STATUS PATTERN TOOL ARGS...: exit status and a line of output
expect() {
	local want=$1 pat=$2 got
	shift 2
	"$@" >"$tmp/out" 2>&1
	got=$?
	[[ $got == "$want" ]] || fail "$*: exit $got, wanted $want"
	[[ -z "$pat" ]] || grep -qE -- "$pat" "$tmp/out" ||
		fail "$*: no line matching '$pat'"
}

"$B/rb-write" 2 ns "$tmp/v.img" || { fail "rb-write"; exit 1; }
"$B/rb-write" 1 ns "$tmp/w.img" || { fail "rb-write"; exit 1; }
want=$("$B/refs-ls" -R "$tmp/v.img") || fail "listing of the bare volume"

mk gpt.img --part "$tmp/v.img" --part blank:1048576
mk gpt4k.img --sector 4096 --part blank:1048576 --part "$tmp/v.img"
mk mbr.img --scheme mbr --part blank:1048576 --part "$tmp/v.img"
mk vhd.img --damage primary --vhd fixed --part "$tmp/v.img"
mk two.img --part "$tmp/v.img" --part "$tmp/w.img"
mk both.img --damage both --part "$tmp/v.img"
mk dyn.img --vhd dynamic --part "$tmp/v.img"
mk none.img --part blank:1048576
sha=$(sha256sum "$tmp"/*.img)

# found by itself, the same tree as the bare volume
for d in gpt gpt4k mbr vhd; do
	got=$("$B/refs-ls" -R "$tmp/$d.img") || fail "$d: refs-ls"
	[[ "$got" == "$want" ]] || fail "$d: tree differs from the volume"
	expect 0 'ReFS version: +3\.14' "$B/refs-info" "$tmp/$d.img"
	# the volume opens (the ns volume holds no file data)
	expect 1 "Missing: not found" "$B/refs-cat" "$tmp/$d.img" Missing
done

# the listing
expect 0 'GPT, 512-byte sectors' "$B/refs-ls" --partitions "$tmp/gpt.img"
expect 0 '^  1 +1048576 +1048576 .*ReFS 3\.14  part1$' \
	"$B/refs-ls" --partitions "$tmp/gpt.img"
expect 0 '^  2 +2097152 +1048576 .*not ReFS  part2$' \
	"$B/refs-info" --partitions "$tmp/gpt.img"
expect 0 'GPT, 4096-byte sectors' "$B/refs-cat" --partitions "$tmp/gpt4k.img"
expect 0 '^  2 .*0x07 .*ReFS 3\.14' "$B/refs-ls" --partitions "$tmp/mbr.img"
expect 0 'backup GPT \(primary damaged\)' \
	"$B/refs-ls" --partitions "$tmp/vhd.img"
expect 0 'fixed VHD image, virtual disk' \
	"$B/refs-ls" --partitions "$tmp/vhd.img"
expect 0 'no partition table.*' "$B/refs-ls" --partitions "$tmp/v.img"
expect 0 '^  1 +0 +1048576 +- +ReFS 3\.14' "$B/refs-ls" --partitions "$tmp/v.img"
expect 2 'usage' "$B/refs-ls" --partitions "$tmp/gpt.img" Docs

# choosing
expect 0 '^Readme.txt$' "$B/refs-ls" --partition 1 "$tmp/gpt.img"
expect 2 'partition 2 holds no ReFS volume' \
	"$B/refs-ls" --partition 2 "$tmp/gpt.img"
expect 2 'there is no partition 9' "$B/refs-ls" --partition 9 "$tmp/gpt.img"
expect 2 'usage' "$B/refs-ls" --partition 0 "$tmp/gpt.img"
expect 2 'usage' "$B/refs-ls" --partition x "$tmp/gpt.img"
expect 2 'usage' "$B/refs-ls" --offset -1 "$tmp/gpt.img"
expect 2 '2 ReFS partitions, choose one with --partition' \
	"$B/refs-ls" "$tmp/two.img"
expect 2 'ReFS 3\.7' "$B/refs-ls" "$tmp/two.img"	# the list follows
expect 0 'ReFS version: +3\.7' "$B/refs-info" --partition 2 "$tmp/two.img"
expect 2 'no ReFS volume found' "$B/refs-ls" "$tmp/none.img"
expect 2 'damaged partition table \(give --offset\)' \
	"$B/refs-ls" "$tmp/both.img"
expect 0 '^Readme.txt$' "$B/refs-ls" --offset 1048576 "$tmp/both.img"
# --offset wins over --partition
expect 0 '^Readme.txt$' "$B/refs-ls" --partition 2 --offset 0x100000 \
	"$tmp/gpt.img"
expect 2 'offset 99999999 is outside the image' \
	"$B/refs-ls" --offset 99999999 "$tmp/gpt.img"
# a dynamic VHD footer without its header (spec 021: opened, refused)
expect 2 'damaged dynamic VHD header' "$B/refs-ls" "$tmp/dyn.img"
expect 2 'not a file or block device' "$B/refs-ls" "$tmp"
expect 2 'cannot open: No such file' "$B/refs-ls" "$tmp/missing.img"

# help, version, unknown options (FR-040)
for t in refs-info refs-ls refs-cat refs-extract; do
	expect 0 "^$t \(linux-refs\) " "$B/$t" --version
	expect 0 "^usage: $t " "$B/$t" --help
	expect 0 '--partitions' "$B/$t" --help
	"$B/$t" --help 2>/dev/null >/dev/null || fail "$t --help"
	[[ -z "$("$B/$t" --help 2>&1 >/dev/null)" ]] ||
		fail "$t --help writes to stderr"
	expect 2 '^usage: ' "$B/$t" --no-such-option "$tmp/gpt.img"
	[[ -z "$("$B/$t" --no-such-option x 2>/dev/null)" ]] ||
		fail "$t usage on stdout"
done

# nothing was written to the inputs (FR-093)
[[ "$(sha256sum "$tmp"/*.img)" == "$sha" ]] || fail "an input image changed"

if ((fails)); then
	echo "refs-part-test: $fails failed"
	exit 1
fi
echo "refs-part-test: all passed"
