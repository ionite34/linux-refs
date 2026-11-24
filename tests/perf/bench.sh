#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# bench.sh: the benchmark of spec 012 (T004). One test VM per volume pair
# (a ReFS lab volume and its NTFS twin with the same data), booted with
# the perf kernel (tests/kernel/config/perf.config: ntfs3 next to the
# built-in ReFS driver); the init times both, one after the other
# (tests/kernel/init.c, benchmark mode). The records of all pairs go to
# DIR/records.jsonl, named by the ReFS image's base name; compare.py makes
# the factors against ntfs3 and the change against a baseline. Run it
# only when the machine is otherwise idle: the numbers are compared
# between runs.
#
# Usage: tests/perf/bench.sh [--cpus LIST] BZIMAGE DIR REFS_IMAGE[:NTFS_IMAGE]...
#   --cpus LIST   the VM's CPUs (default 0,2,4,6: P-cores without their
#                 hyperthread siblings on the owner's laptop)
# Exit status: 0 every VM ran and every pair gave records, 1 not, 2 usage.
set -uo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
cpus=0,2,4,6
if [[ ${1:-} == --cpus ]]; then
	cpus=${2:?usage}
	shift 2
fi
bz=${1:?usage: bench.sh [--cpus LIST] BZIMAGE DIR REFS_IMAGE[:NTFS_IMAGE]...}
dir=${2:?usage: bench.sh [--cpus LIST] BZIMAGE DIR REFS_IMAGE[:NTFS_IMAGE]...}
shift 2
(($#)) || { echo "bench: no volumes"; exit 2; }
mkdir -p "$dir/logs"
: >"$dir/records.jsonl"
fail=0
for pair in "$@"; do
	refs=${pair%%:*}
	ntfs=${pair#*:}
	[[ $ntfs == "$pair" ]] && ntfs=
	tag=$(basename "${refs%.*}")
	args=("$refs::bench=refs")
	[[ -n $ntfs ]] && args+=("$ntfs::bench=ntfs3")
	echo "bench: $tag${ntfs:+ and its NTFS twin}"
	if ! REFS_LOG_DIR=$dir/logs/$tag REFS_NO_KUNIT=1 REFS_VM_CPUS=$cpus \
		VM_TIMEOUT=${VM_TIMEOUT:-3600} "$repo/tests/kernel/run.sh" "$bz" \
		"${args[@]}" >"$dir/logs/$tag.out" 2>&1; then
		echo "bench: FAIL $tag (log: $dir/logs/$tag.out)"
		fail=1
		continue
	fi
	n=0
	for l in "$dir/logs/$tag"/*.listing; do
		while IFS= read -r line; do
			[[ $line == '{"bench"'* ]] || continue
			# the pair's tag instead of the disk's serial
			echo "{\"bench\":\"$tag\",${line#*\",}" >>"$dir/records.jsonl"
			n=$((n + 1))
		done <"$l"
	done
	echo "bench: $tag: $n records"
	((n)) || fail=1
done
exit $fail
