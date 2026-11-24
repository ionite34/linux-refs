#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# save-baseline.sh: store a release's benchmark once (spec 012 T004,
# T011), so later releases compare against it without measuring it again:
#   tests/perf/baseline/VERSION.json          summary (compare.py --out)
#   tests/perf/baseline/VERSION.records.jsonl the raw records
#   tests/perf/baseline/VERSION.machine       where it was measured
# Stored numbers compare only on the same machine and setup; the gate's
# speed step skips a baseline from another machine (release-gate.sh).
#
# Usage: tests/perf/save-baseline.sh VERSION BENCH_DIR BZIMAGE [VM_CPUS]
#   BENCH_DIR  a finished bench.sh directory (its records.jsonl)
#   BZIMAGE    the perf kernel the records were measured with
set -euo pipefail
repo=$(cd "$(dirname "$0")/../.." && pwd)
ver=${1:?usage: save-baseline.sh VERSION BENCH_DIR BZIMAGE [VM_CPUS]}
dir=${2:?usage: save-baseline.sh VERSION BENCH_DIR BZIMAGE [VM_CPUS]}
bz=${3:?usage: save-baseline.sh VERSION BENCH_DIR BZIMAGE [VM_CPUS]}
cpus=${4:-0,2,4,6}
out=$repo/tests/perf/baseline
rec=$dir/records.jsonl

[[ -s $rec ]] || { echo "save-baseline: no records in $rec"; exit 1; }
for f in "$ver.json" "$ver.records.jsonl" "$ver.machine"; do
	[[ ! -e $out/$f ]] || { echo "save-baseline: $out/$f exists"; exit 1; }
done
mkdir -p "$out"
python3 -I "$repo/tests/perf/compare.py" --out "$out/$ver.json" "$rec"
cp "$rec" "$out/$ver.records.jsonl"
"$repo/tests/perf/machine.sh" "$bz" "$cpus" >"$out/$ver.machine"
echo "save-baseline: $ver stored ($(wc -l <"$rec") records)"
