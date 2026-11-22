#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# kernel-integrate.sh: add the ReFS driver to a kernel source tree (spec
# 008 T003): copy fs/refs (sources, Kbuild, Kconfig, the KUnit suites),
# add "source fs/refs/Kconfig" to fs/Kconfig next to NTFS3 and the obj-
# line to fs/Makefile. Running it again only refreshes the copy.
# Then CONFIG_REFS_FS=y or =m (and CONFIG_REFS_FS_KUNIT_TEST).
#
# Usage: scripts/kernel-integrate.sh KERNEL_TREE
set -euo pipefail
tree=${1:?usage: kernel-integrate.sh KERNEL_TREE}
src=$(cd "$(dirname "$0")/.." && pwd)
[[ -f "$tree/fs/Kconfig" && -f "$tree/fs/Makefile" ]] ||
	{ echo "kernel-integrate: $tree is not a kernel source tree" >&2; exit 1; }

# fs/refs as in the working tree: tracked and new files, no build output
rm -rf "$tree/fs/refs"
mkdir -p "$tree/fs/refs"
(cd "$src" && git ls-files --cached --others --exclude-standard fs/refs) | while read -r f; do
	mkdir -p "$tree/$(dirname "$f")"
	cp "$src/$f" "$tree/$f"
done

if ! grep -q 'source "fs/refs/Kconfig"' "$tree/fs/Kconfig"; then
	if grep -q 'source "fs/ntfs3/Kconfig"' "$tree/fs/Kconfig"; then
		sed -i '/source "fs\/ntfs3\/Kconfig"/a source "fs/refs/Kconfig"' \
			"$tree/fs/Kconfig"
	else
		echo 'source "fs/refs/Kconfig"' >>"$tree/fs/Kconfig"
	fi
fi
if ! grep -q 'CONFIG_REFS_FS' "$tree/fs/Makefile"; then
	echo 'obj-$(CONFIG_REFS_FS)		+= refs/' >>"$tree/fs/Makefile"
fi
echo "kernel-integrate: fs/refs added to $tree"
