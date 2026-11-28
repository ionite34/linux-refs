#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# refs-extract-test.sh: refs-extract on the namespace volume of the test
# builder (spec 006 T009): options and refusals, directories with their
# times and stored names, the failure path (the builder's files carry no
# data attribute, so every file fails: reported, removed or kept as
# .partial, exit 1), no overwriting without --force, nothing written
# through a symlink in DEST, the input unchanged. File data, holes, hard
# links, links and streams are checked on the lab images (tests/lab,
# extract-check.py). Run by "make test".
# Exit status: 0 all passed, 1 a test failed.

set -u
# synthetic volumes have small containers (refs_vbr_any_container_size;
# honoured by the test build only, -DREFS_TEST_HOOKS)
export REFS_TEST_ANY_CONTAINER_SIZE=1
B="${1:-userspace/build/test}"	# the test build (make test)
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
fails=0
X="$B/refs-extract"

fail() {
	echo "refs-extract-test: FAIL: $*"
	fails=$((fails + 1))
}

# expect STATUS PATTERN COMMAND...: exit status and a line of output
expect() {
	local want=$1 pat=$2 got
	shift 2
	"$@" >"$tmp/out" 2>&1
	got=$?
	[[ $got == "$want" ]] || fail "$*: exit $got, wanted $want"
	[[ -z "$pat" ]] || grep -qE -- "$pat" "$tmp/out" ||
		fail "$*: no line matching '$pat'"
}

# FILETIME of the builder's records (rb_ns_record_info()) as ns
ft_ns() {	# FILE_NUMBER SUBDIR_ID
	echo $(((133000000000000000 + $1 * 1000 + $2 + 1 - 116444736000000000) * 100))
}

"$B/rb-write" 2 ns "$tmp/v.img" || { fail "rb-write"; exit 1; }
sha=$(sha256sum "$tmp/v.img")

# arguments
expect 2 '^usage: refs-extract ' "$X"
expect 2 '^usage: ' "$X" "$tmp/v.img" /
expect 2 '^usage: ' "$X" --driveletter 12 "$tmp/v.img" / "$tmp/d"
expect 2 '^usage: ' "$X" --driveletter : "$tmp/v.img" / "$tmp/d"
expect 0 '^refs-extract \(linux-refs\) ' "$X" --version
expect 0 '--driveletter X' "$X" --help
: >"$tmp/file"
expect 2 'not a directory' "$X" "$tmp/v.img" / "$tmp/file"
expect 2 'cannot create' "$X" "$tmp/v.img" / "$tmp/no/such/dir"
expect 2 'volume cannot be opened|no ReFS volume' "$X" "$tmp/file" / "$tmp/d0"

# a missing PATH: exit 1, nothing written
expect 1 'Nope: not found' "$X" "$tmp/v.img" /Nope "$tmp/d1"
[[ -z "$(ls -A "$tmp/d1")" ]] || fail "missing PATH wrote something"

# review finding 15: "." and ".." in PATH never leave DEST
mkdir -p "$tmp/box/d"
for p in .. Docs/.. ./Docs Docs/./x; do
	expect 1 'are not accepted in PATH' "$X" "$tmp/v.img" "$p" "$tmp/box/d"
done
[[ "$(ls -A "$tmp/box")" == d && -z "$(ls -A "$tmp/box/d")" ]] ||
	fail "a dot path wrote outside or into DEST: $(ls -A "$tmp/box")"

# the whole volume: directories with their times, every file reported
expect 1 '0 files, 3 directories, 0 links' "$X" "$tmp/v.img" / "$tmp/d2"
for d in Docs Many Case; do
	[[ -d "$tmp/d2/$d" && ! -L "$tmp/d2/$d" ]] || fail "no directory $d"
done
[[ $(stat -c %.9Y "$tmp/d2/Docs" | tr -d .) == "$(ft_ns 0 $((0x701)))" ]] ||
	fail "time of Docs: $(stat -c %.9Y "$tmp/d2/Docs")"
[[ $(stat -c %.9Y "$tmp/d2/Many" | tr -d .) == "$(ft_ns 0 $((0x702)))" ]] ||
	fail "time of Many"
grep -q '^refs-extract: Readme.txt: is damaged' "$tmp/out" ||
	fail "Readme.txt not reported"
grep -q '^refs-extract: Many/f042: ' "$tmp/out" || fail "f042 not reported"
[[ -z "$(find "$tmp/d2" -type f)" ]] || fail "a failed file was left behind"

# a file whose data cannot be opened: nothing is created, also with
# --keep-partial (partial data is tested on the lab images)
expect 1 'Readme.txt: is damaged' "$X" --keep-partial "$tmp/v.img" \
	/Readme.txt "$tmp/d3"
[[ -z "$(ls -A "$tmp/d3")" ]] || fail "--keep-partial without data"

# PATH in another case: created with the stored names, below DEST
expect 1 '' "$X" "$tmp/v.img" /docs/b.txt "$tmp/d4"
[[ -d "$tmp/d4/Docs" && ! -e "$tmp/d4/docs" ]] || fail "stored name of Docs"
grep -q '^refs-extract: Docs/B.TXT: ' "$tmp/out" || fail "stored name B.TXT"
expect 1 '0 files, 1 directories' "$X" "$tmp/v.img" /DOCS "$tmp/d5"
[[ -d "$tmp/d5/Docs" ]] || fail "PATH Docs"

# an existing file is not replaced without --force
mkdir -p "$tmp/d6"
echo keep >"$tmp/d6/Docs"
expect 1 'Docs: exists in DEST \(use --force' "$X" "$tmp/v.img" /Docs "$tmp/d6"
[[ $(cat "$tmp/d6/Docs") == keep ]] || fail "existing file replaced"
expect 1 '1 directories' "$X" --force "$tmp/v.img" /Docs "$tmp/d6"
[[ -d "$tmp/d6/Docs" ]] || fail "--force did not replace"

# a symlink in DEST is never followed
mkdir -p "$tmp/d7" "$tmp/outside"
ln -s "$tmp/outside" "$tmp/d7/Many"
expect 1 'Many: exists in DEST' "$X" "$tmp/v.img" / "$tmp/d7"
[[ -z "$(ls -A "$tmp/outside")" ]] || fail "wrote through a symlink in DEST"
[[ -L "$tmp/d7/Many" ]] || fail "the symlink in DEST was replaced"
expect 1 '' "$X" --force "$tmp/v.img" / "$tmp/d7"
[[ -d "$tmp/d7/Many" && ! -L "$tmp/d7/Many" ]] || fail "--force on a symlink"
[[ -z "$(ls -A "$tmp/outside")" ]] || fail "--force wrote through a symlink"

# --json summary
"$X" --json "$tmp/v.img" /Docs "$tmp/d8" >"$tmp/j" 2>/dev/null
python3 -I -c 'import json,sys; d=json.load(open(sys.argv[1])); sys.exit(not (d["directories"] == 1 and d["files"] == 0 and d["failed"] >= 3))' \
	"$tmp/j" || fail "--json summary: $(cat "$tmp/j")"

# the input was not written (FR-093)
[[ "$(sha256sum "$tmp/v.img")" == "$sha" ]] || fail "the image changed"

if ((fails)); then
	echo "refs-extract-test: $fails failed"
	exit 1
fi
echo "refs-extract-test: all passed"
