#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
#
# itest-images.sh: write the image list for "make itest" (spec 003 T018)
# from the *.meta.json files of the image cache. One line per image:
#   <vhd path> <partition offset> <ReFS version> <cluster size> <dataset>
# The tests read the cached VHDs themselves (read-only, through the
# partition offset), so the SHA256 in the metadata can be checked after
# the tests (FR-094).
#
# Usage: itest-images.sh [cache dir]   (default: the lab's image cache)
set -euo pipefail
cache="${1:-$HOME/Projects/linux-refs-images/cache}"
[[ -d "$cache" ]] || { echo "itest-images: no cache at $cache" >&2; exit 1; }
# Only the supported versions' folders: other folders of the cache (upgrade
# captures, 4Kn volumes, ReFS 3.1 images) have their own test passes.
find "$cache"/refs-3.1 "$cache"/refs-3.2/ "$cache"/refs-3.3/ "$cache"/refs-3.4 \
	"$cache"/refs-3.7 "$cache"/refs-3.14 -maxdepth 1 \
	-name '*.meta.json' 2>/dev/null | sort | while read -r meta; do
	vhd="${meta%.meta.json}.vhd"
	[[ -f "$vhd" ]] || continue
	jq -r --arg vhd "$vhd" \
		'"\($vhd) \(.partition_offset) \(.refs_version) \(.cluster_size) \(.dataset)"' \
		"$meta"
done
