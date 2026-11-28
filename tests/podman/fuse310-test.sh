#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# fuse310-test.sh: build the tools and refs-fuse against libfuse 3.10, the
# oldest supported version (spec 007 T010; owner: libfuse 3.10 or later on
# Linux 6.18 or later), and run refs-fuse-test.sh there. Ubuntu 22.04
# ships libfuse 3.10.5; the container only supplies the library, the
# kernel is the host's. The builder image is cached
# (localhost/linux-refs-build:fuse310) and built at low priority.
# Usage: tests/podman/fuse310-test.sh   (from the repository root)
set -euo pipefail
img=localhost/linux-refs-build:fuse310
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
if ! podman image exists "$img"; then
	nice -n 19 ionice -c3 podman build -q -t "$img" \
		-f tests/podman/Containerfile.fuse310 tests/podman
fi
git archive --format=tar HEAD -o "$work/src.tar"
nice -n 19 podman run --rm --device /dev/fuse --cap-add SYS_ADMIN \
	-v "$work/src.tar:/src.tar:ro" "$img" bash -c '
	set -e
	mkdir /src && tar -xf /src.tar -C /src && cd /src
	make -C userspace -j8 B=build/test CFLAGS="-O2 -g -DREFS_TEST_HOOKS" \
		tools >/tmp/build.log 2>&1 || { tail -20 /tmp/build.log; exit 1; }
	userspace/build/test/refs-fuse --version
	bash tests/tools/refs-fuse-test.sh userspace/build/test'
