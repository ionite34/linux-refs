#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
#
# manifest-tsv.py: one line per manifest path for the C lab suite's lookup
# cases (spec 004 T012): "variant is_dir file_number dir_id link_count
# path_utf16le_hex". Variant 1 is the path with ASCII letters in the other
# case (never Unicode case rules; skipped in the case-sensitive directory
# and in the 10,000-entry "many" directory, whose every name the C case
# lab_ns_search_equals_scan looks up in both cases).
# The manifest's excluded folders are left out.
#
# Usage: manifest-tsv.py MANIFEST.json > paths.tsv

import json
import sys

def swap(p):
    return "".join(c.lower() if "A" <= c <= "Z" else
                   c.upper() if "a" <= c <= "z" else c for c in p)


def main():
    m = json.load(open(sys.argv[1], encoding="utf-8"))
    excl = set(m.get("excluded", []))
    v1x = str((m.get("volume") or {}).get("refs_version", "")).startswith("1.")
    for e in m["entries"]:
        p = e["path"]
        top = p.split("/")[0]
        if top in excl:
            continue
        fid = bytes.fromhex(e["file_id"])
        fno = int.from_bytes(fid[8:16], "little")
        did = int.from_bytes(fid[16:24], "little")
        if v1x:      # ReFS 1.x: the directory first (F-V1X-019)
            fno, did = did, fno
        is_dir = e["type"] in ("dir", "junction") or \
            (e["type"] == "symlink" and fno == 0)
        rows = [(0, p)]
        parts = p.split("/")
        if "case-sensitive" not in parts and parts[0] != "many" and \
                swap(p) != p:
            rows.append((1, swap(p)))
        for variant, path in rows:
            print(variant, int(is_dir), fno, did, e["link_count"],
                  path.encode("utf-16-le").hex())


if __name__ == "__main__":
    main()
