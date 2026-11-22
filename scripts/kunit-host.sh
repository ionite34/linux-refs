#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# kunit-host.sh: run the KUnit tests of refs.ko in the running kernel.
# For the owner, as root. The signing key never leaves its location: the
# script signs a temporary copy of the module, loads it (KUnit runs the
# suites on load), collects the KTAP result, unloads it and deletes the copy.
#
# Prerequisites: a kernel with CONFIG_KUNIT=y (CONFIG_KUNIT_DEBUGFS=y
# recommended; required when CONFIG_KUNIT_AUTORUN_ENABLED=n), and a test
# build of the module made as a normal user:
#   make ktest
#
# Usage (as root, from the repository root):
#   scripts/kunit-host.sh <signing-key> <certificate> [module.ko]
# If the key file also contains the certificate, pass it twice.
#
# Output: the KTAP result on stdout and in ktest-results.ktap (readable by
# everyone). Exit status: 0 all tests passed, 1 a test failed, 2 setup error.

set -euo pipefail

die() {
	echo "kunit-host: $*" >&2
	exit 2
}

[[ $EUID -eq 0 ]] || die "run as root"
key="${1:-}"
cert="${2:-}"
mod="${3:-fs/refs/refs.ko}"
[[ -r "$key" && -r "$cert" ]] || die "usage: $0 <signing-key> <certificate> [module.ko]"
[[ -f "$mod" ]] || die "module not found: $mod (run 'make ktest' first)"

kdir="/lib/modules/$(uname -r)/build"
[[ -x "$kdir/scripts/sign-file" ]] || die "no $kdir/scripts/sign-file"
grep -q '^CONFIG_KUNIT=y' "$kdir/.config" || die "running kernel has no CONFIG_KUNIT=y"
hash=$(sed -n 's/^CONFIG_MODULE_SIG_HASH="\(.*\)"/\1/p' "$kdir/.config")
[[ -n "$hash" ]] || die "CONFIG_MODULE_SIG_HASH not found"

vermagic=$(modinfo -F vermagic "$mod")
[[ "$vermagic" == "$(uname -r) "* ]] || die "module built for '$vermagic', running $(uname -r)"
readelf -SW "$mod" | grep -q '\.kunit_test_suites' ||
	die "module has no KUnit suites (build it with 'make ktest')"
if lsmod | awk '{print $1}' | grep -qx refs; then
	die "a refs module is already loaded"
fi

tmp=$(mktemp -d)
trap 'lsmod | awk "{print \$1}" | grep -qx refs && rmmod refs; rm -rf "$tmp"' EXIT
cp -- "$mod" "$tmp/refs.ko"
"$kdir/scripts/sign-file" "$hash" "$key" "$cert" "$tmp/refs.ko"

mountpoint -q /sys/kernel/debug || mount -t debugfs none /sys/kernel/debug || true
marker="kunit-host-$$-$(date +%s)"
echo "$marker" >/dev/kmsg
insmod "$tmp/refs.ko"
sleep 1
# With CONFIG_KUNIT_AUTORUN_ENABLED=n (kunit.autorun=0) the suites do not run
# on load; start them through debugfs then.
for d in /sys/kernel/debug/kunit/refs_*; do
	[[ -d "$d" ]] || continue
	if ! grep -qE '^ *(not )?ok [0-9]+ refs_' "$d/results" 2>/dev/null &&
		[[ -w "$d/run" ]]; then
		echo 1 >"$d/run"
	fi
done
sleep 1

out="ktest-results.ktap"
: >"$out"
results=$(ls /sys/kernel/debug/kunit/refs_*/results 2>/dev/null || true)
if [[ -n "$results" ]]; then
	for r in $results; do
		cat "$r" >>"$out"
	done
else
	# No KUNIT_DEBUGFS: take the KTAP lines logged after our marker.
	dmesg | sed -n "/$marker/,\$p" | sed -n 's/^\[[^]]*\] //p' |
		grep -E 'KTAP|# Subtest|^ *(not )?ok |^ *1\.\.|# ' >>"$out" || true
fi
rmmod refs
chmod 0644 "$out"
cat "$out"

grep -qE '^ *ok [0-9]+ refs_' "$out" || die "no suite result found"
if grep -qE '^ *not ok ' "$out"; then
	echo "kunit-host: FAILED"
	exit 1
fi
echo "kunit-host: all KUnit tests passed"
