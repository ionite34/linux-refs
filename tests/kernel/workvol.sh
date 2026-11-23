# SPDX-License-Identifier: GPL-2.0-only
# shellcheck shell=bash
#
# workvol.sh: sourced by every script that writes to the work volume
# /mnt/vm (VM work disks, logs, kernel builds, gate results, extracted
# trees). Where /mnt/vm is a separate volume it must be mounted first:
# writing to the bare mountpoint fills the root file system, and the
# results disappear under the volume once it is mounted (2026-11-23). A
# machine where /mnt/vm is meant to be a plain directory says so once:
#   touch /mnt/vm/.linux-refs-workvol
#
# refs_workvol_check NAME [PATH...]: exits 2 with a message when a PATH (by
# default /mnt/vm) lies on /mnt/vm and /mnt/vm is neither mounted nor
# marked; paths elsewhere (moved there with the scripts' variables) pass.

refs_workvol_check() {
	local name=$1 p w=/mnt/vm
	shift
	(($#)) || set -- "$w"
	for p in "$@"; do
		[[ $p == "$w" || $p == "$w"/* ]] || continue
		mountpoint -q "$w" && return 0
		[[ -e $w/.linux-refs-workvol ]] && return 0
		echo "$name: $w is not mounted: mount the work volume first" >&2
		echo "$name: (if $w is meant to be a plain directory: touch $w/.linux-refs-workvol)" >&2
		exit 2
	done
	return 0
}
