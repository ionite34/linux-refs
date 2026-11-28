#!/usr/bin/env bash
# SPDX-License-Identifier: GPL-2.0-only
#
# Review R2 (1.5.1): a stored parent path is checked through
# /proc/self/fd. Without /proc (here an empty tmpfs over it, in an
# unprivileged user and mount namespace) the tool must say so, not
# "outside the image's folder", and --parent must still work.
# Usage: r02-no-proc.sh [BUILD_DIR]
# Exit: 0 clean, 1 a difference, 77 no qemu-img or no user namespaces.
set -u
root=$(cd "$(dirname "$0")/../.." && pwd)
b=${1:-$root/userspace/build/test}
command -v qemu-img >/dev/null && command -v unshare >/dev/null || exit 77
unshare -rm true 2>/dev/null || exit 77
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
qemu-img create -q -f qcow2 "$tmp/base.qcow2" 64M &&
	qemu-img create -q -f qcow2 -b base.qcow2 -F qcow2 "$tmp/child.qcow2" ||
	exit 77
rc=0
out=$(unshare -rm sh -c 'mount -t tmpfs none /proc && "$1" "$2"' sh \
	"$b/refs-info" "$tmp/child.qcow2" 2>&1)
case $out in
*"/proc/self/fd, which is not available"*) echo "r02: no /proc: told so" ;;
*) echo "r02: no /proc: unexpected: $out"; rc=1 ;;
esac
out=$(unshare -rm sh -c 'mount -t tmpfs none /proc && "$1" --parent "$3" "$2"' sh \
	"$b/refs-info" "$tmp/child.qcow2" "$tmp/base.qcow2" 2>&1)
case $out in
*"no ReFS volume found"*) echo "r02: no /proc, --parent: opened" ;;
*) echo "r02: no /proc, --parent: unexpected: $out"; rc=1 ;;
esac
exit $rc
