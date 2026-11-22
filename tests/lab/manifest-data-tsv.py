#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
#
# manifest-data-tsv.py: one line per file data stream, named stream and
# snapshot of a lab manifest, for the C lab suite's data cases (spec 005
# T014): "kind flags size sha256 path_utf16le_hex name_utf16le_hex".
# kind: F (unnamed data of a file), S (named stream, of a file or a
# directory), P (snapshot); flags: "i" for files with integrity streams,
# "-" otherwise; name is "-" for F. The manifest's excluded folders are
# left out. Test tooling only (reads our own lab manifests).
#
# Usage: manifest-data-tsv.py MANIFEST.json > data.tsv

import json
import sys


def hexname(s):
    return s.encode("utf-16-le").hex()


def main():
    m = json.load(open(sys.argv[1], encoding="utf-8"))
    excl = set(m.get("excluded", []))
    for e in m["entries"]:
        p = e["path"]
        if p.split("/")[0] in excl:
            continue
        flags = "i" if any(f.startswith("integrity")
                           for f in e.get("features") or []) else "-"
        if e["type"] == "file" and e.get("sha256"):
            print("F", flags, e["size"], e["sha256"], hexname(p), "-")
        for s in e.get("streams") or []:
            kind = "P" if s.get("type") == "$SNAPSHOT" else "S"
            if not s.get("sha256"):
                continue
            print(kind, flags, s["size"], s["sha256"], hexname(p),
                  hexname(s["name"]))


if __name__ == "__main__":
    main()
