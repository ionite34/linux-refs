#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""compression-check.py - a volume with a compressed container read with
refs-cat (Q-002; F-FEAT-022, F-FEAT-027, F-FEAT-032; cache/compression,
EXP-055 and EXP-056).

Every file of the manifest must either read byte-identical to it or be
refused as not supported ("uses a form this reader does not support",
-EOPNOTSUPP): never wrong data, never "damaged". With --refused N exactly
N files must be refused (the files with data in the compressed container).
Test tooling only.

usage: compression-check.py [--refused N] REFS_CAT MANIFEST IMAGE
Exit status: 0 as expected, 1 not, 2 usage.
"""
import argparse
import hashlib
import json
import subprocess
import sys

NOT_SUPPORTED = "uses a form this reader does not support (-95)"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--refused", type=int)
    ap.add_argument("cat")
    ap.add_argument("manifest")
    ap.add_argument("image")
    a = ap.parse_args()
    man = json.load(open(a.manifest, encoding="utf-8-sig"))
    files = [e for e in man["entries"] if e["type"] == "file"]
    equal = refused = 0
    bad = []
    for e in files:
        r = subprocess.run([a.cat, a.image, e["path"]], capture_output=True,
                           timeout=600)
        if r.returncode == 0:
            if hashlib.sha256(r.stdout).hexdigest() == e["sha256"]:
                equal += 1
            else:
                bad.append(f"{e['path']}: WRONG DATA without an error")
            continue
        last = r.stderr.decode("utf-8", "replace").strip().splitlines()[-1:]
        if last and last[0].endswith(NOT_SUPPORTED):
            refused += 1
        else:
            bad.append(f"{e['path']}: {last}")
    if a.refused is not None and refused != a.refused:
        bad.append(f"{refused} files refused, want {a.refused}")
    print(f"compression-check: {len(files)} files: {equal} equal, "
          f"{refused} refused as not supported, {len(bad)} wrong")
    for line in bad[:6]:
        print("    " + line)
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
