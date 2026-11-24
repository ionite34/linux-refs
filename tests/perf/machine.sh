#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# machine.sh: describe where a benchmark runs, one "key: value" per line.
# The "cpu" and "vm" lines decide whether two benchmarks are comparable
# (release-gate.sh); the rest is for the reader.
#
# Usage: tests/perf/machine.sh BZIMAGE [VM_CPUS]
set -euo pipefail
bz=${1:?usage: machine.sh BZIMAGE [VM_CPUS]}
cpus=${2:-0,2,4,6}
cpu=$(sed -n 's/^model name[[:space:]]*: //p' /proc/cpuinfo | head -1)
kver=$(file -b "$bz" | sed -n 's/.*version \([^ ]*\).*/\1/p')
echo "cpu: $cpu"
echo "vm: cpus $cpus, 2048 MiB"
echo "test-kernel: ${kver:-unknown}"
echo "host-kernel: $(uname -r)"
echo "memory: $(sed -n 's/^MemTotal:[[:space:]]*//p' /proc/meminfo)"
