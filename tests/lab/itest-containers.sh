#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# itest-containers.sh: spec 021 T006. Every base lab image (a fixed VHD) is
# converted with qemu-img into the containers the image layer reads: VHDX
# dynamic, VHD dynamic, qcow2 version 2, qcow2 with zstd-compressed
# clusters, qcow2 with extended L2 entries, and an empty qcow2 overlay over
# the VHDX (a backing chain). For each:
#   - the whole virtual disk through the image layer (rb-imgcat) has the
#     SHA-256 of the original disk;
#   - refs-info --check finds nothing, the tree through refs-ls matches the
#     manifest, refs-cat reads a sample of files and every stream equal.
# The conversions are made one image at a time in $work and removed after.
#
# Usage: tests/lab/itest-containers.sh [FOLDER...]   (default: the base
#        images of refs-3.4, refs-3.7, refs-3.14 and refs-3.1)
#   REFS_CACHE  the lab cache (default ~/Projects/linux-refs-images/cache)
#   WORK        scratch for the conversions (default /mnt/vm/r2-test/itest)
set -u
cd "$(dirname "$0")/../.." || exit 1
B=${B:-userspace/build}
cache=${REFS_CACHE:-$HOME/Projects/linux-refs-images/cache}
work=${WORK:-/mnt/vm/r2-test/itest}
folders=("$@")
((${#folders[@]})) || folders=(refs-3.4 refs-3.7 refs-3.14 refs-3.1)
N="nice -n 19 ionice -c3"
fails=0 n=0
mkdir -p "$work"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
# shellcheck source=tests/lab/fuse-lib.sh
. tests/lab/fuse-lib.sh

for t in qemu-img "$B/rb-imgcat" "$B/refs-ls" "$B/refs-cat" "$B/refs-info"; do
	command -v "$t" >/dev/null || { echo "itest-containers: missing $t"; exit 2; }
done

convert() {	# NAME SRC: the container NAME of SRC in $work
	local src=$2 out=$work/$1
	rm -f "$out"
	case $1 in
	vhdx-dyn.vhdx) $N qemu-img convert -f vpc -O vhdx "$src" "$out" ;;
	vpc-dyn.vhd) $N qemu-img convert -f vpc -O vpc \
		-o subformat=dynamic,force_size=on "$src" "$out" ;;
	qc-v2.qcow2) $N qemu-img convert -f vpc -O qcow2 -o compat=0.10 \
		"$src" "$out" ;;
	qc-zstd.qcow2) $N qemu-img convert -f vpc -O qcow2 -c \
		-o compression_type=zstd "$src" "$out" ;;
	qc-extl2.qcow2) $N qemu-img convert -f vpc -O qcow2 \
		-o extended_l2=on,cluster_size=128k "$src" "$out" ;;
	ov.qcow2) qemu-img create -q -f qcow2 -b vhdx-dyn.vhdx -F vhdx \
		"$out" ;;
	esac
}

for f in "${folders[@]}"; do
	for vhd in "$cache/$f"/base_*.vhd; do
		[[ -f $vhd ]] || continue
		name=$(basename "$vhd" .vhd)
		man=${vhd%.vhd}.manifest.json
		want=$("$B/rb-imgcat" "$vhd" | cut -d' ' -f1)
		echo "== $f/$name"
		for c in vhdx-dyn.vhdx vpc-dyn.vhd qc-v2.qcow2 qc-zstd.qcow2 \
			qc-extl2.qcow2 ov.qcow2; do
			n=$((n + 1))
			before=$fails
			if ! convert "$c" "$vhd" >"$tmp/err" 2>&1; then
				echo "itest-containers: FAIL qemu-img $c of $name"
				fails=$((fails + 1))
				continue
			fi
			img=$work/$c
			got=$("$B/rb-imgcat" "$img" 2>"$tmp/err" | cut -d' ' -f1)
			if [[ $got != "$want" ]]; then
				echo "itest-containers: FAIL $name as $c: SHA-256 differs"
				sed 's/^/    /' "$tmp/err" | head -4
				fails=$((fails + 1))
				continue
			fi
			if ! "$B/refs-info" --check "$img" >"$tmp/ck" 2>&1 ||
				! grep -q '0 failures, 0 warnings' "$tmp/ck"; then
				echo "itest-containers: FAIL refs-info --check on $name as $c"
				fails=$((fails + 1))
			fi
			if ! "$B/refs-ls" -R --json "$img" >"$tmp/ls.json" 2>"$tmp/err" ||
				! python3 -I tests/lab/manifest-check.py "$man" \
					"$tmp/ls.json" >"$tmp/mc"; then
				echo "itest-containers: FAIL refs-ls tree of $name as $c"
				sed 's/^/    /' "$tmp/mc" "$tmp/err" | head -6
				fails=$((fails + 1))
			fi
			if ! python3 -I tests/lab/refs-cat-check.py "$B/refs-cat" \
				"$man" "$img" auto >"$tmp/rc"; then
				echo "itest-containers: FAIL refs-cat on $name as $c"
				sed 's/^/    /' "$tmp/rc" | head -4
				fails=$((fails + 1))
			fi
			((fails == before)) && echo "   $c ok"
		done
		rm -f "$work"/vhdx-dyn.vhdx "$work"/vpc-dyn.vhd "$work"/qc-*.qcow2 \
			"$work"/ov.qcow2
	done
done
# T008: images made by Windows (cache/vhdx: dynamic and fixed VHDX, dynamic
# VHD, a differencing VHDX over its base; made on Server 2025 by the RE
# track): the whole virtual disk has the SHA-256 Windows read through
# \\.\PhysicalDriveN, and the tree and the files equal the manifest
vx=$cache/vhdx
for o in "$vx"/*.oracle.json; do
	[[ -f $o ]] || continue
	img=${o%.oracle.json}
	name=$(basename "$img")
	n=$((n + 1))
	before=$fails
	want=$(jq -r .sha256 "$o")
	got=$("$B/rb-imgcat" "$img" 2>"$tmp/err" | cut -d' ' -f1)
	if [[ $got != "$want" ]]; then
		echo "itest-containers: FAIL $name: SHA-256 differs from Windows'"
		fails=$((fails + 1))
		continue
	fi
	if ! "$B/refs-ls" -R --json "$img" >"$tmp/ls.json" 2>"$tmp/err" ||
		! python3 -I tests/lab/manifest-check.py "$img.manifest.json" \
			"$tmp/ls.json" >"$tmp/mc" ||
		! python3 -I tests/lab/refs-cat-check.py "$B/refs-cat" \
			"$img.manifest.json" "$img" auto --all >"$tmp/rc"; then
		echo "itest-containers: FAIL tree or files of $name"
		sed 's/^/    /' "$tmp/mc" "$tmp/rc" | head -6
		fails=$((fails + 1))
	fi
	# the same image mounted with refs-fuse (the open path is shared)
	fuse_check "$img" "$img.manifest.json" "$name" itest-containers ||
		fails=$((fails + 1))
	((fails == before)) && echo "   $name (Windows, also refs-fuse) ok"
done
# a VHDX whose VM was powered off while writing: its log is applied in
# memory; Windows' copy that replayed it is the reference. The ReFS volume
# inside was not shut down cleanly either: the file being written then
# (grow.bin) exists only in ReFS's own redo log, which Windows replays at
# mount (release 1.5 R1, spec 026); every other entry must be equal.
if [[ -f $vx/dirty.vhdx ]]; then
	n=$((n + 1))
	if ! "$B/refs-ls" --partitions "$vx/dirty.vhdx" 2>&1 |
		grep -q "log replayed in memory" ||
		! "$B/refs-info" --check "$vx/dirty.vhdx" 2>&1 |
		grep -q '0 failures, 0 warnings' ||
		! "$B/refs-ls" -R --json "$vx/dirty.vhdx" >"$tmp/ls.json" 2>&1; then
		echo "itest-containers: FAIL dirty.vhdx: log replay or check"
		fails=$((fails + 1))
	else
		python3 -I tests/lab/manifest-check.py \
			"$vx/dirty-replayed.vhdx.manifest.json" "$tmp/ls.json" \
			>"$tmp/mc"
		if grep -E '^    ' "$tmp/mc" | grep -qv '^    grow\.bin:'; then
			echo "itest-containers: FAIL dirty.vhdx: entries differ"
			sed 's/^/    /' "$tmp/mc" | head -6
			fails=$((fails + 1))
		else
			echo "   dirty.vhdx (Windows, log) ok"
		fi
	fi
fi

((n)) || { echo "itest-containers: no images"; exit 1; }
if ((fails)); then
	echo "itest-containers: $fails of $n checks FAILED"
	exit 1
fi
echo "itest-containers: $n containers passed"
