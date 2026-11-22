#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
#
# refs-cat-check.py: run refs-cat on a lab image for a sample of files
# (every 500th, plus the first 10 and all files with features) and for
# every named stream and snapshot of the manifest, and compare size and
# SHA-256 with the manifest (spec 005 T013). Every fifth check reads the
# raw output instead of --sha256, so both output paths are covered.
# Test tooling only (our own lab manifests and tool output).
#
# With --all every file is checked, in one refs-cat --sha256 call with all
# paths (spec 005 T018, the upgrade images), and every stream as before.
#
# Usage: refs-cat-check.py REFS_CAT MANIFEST IMAGE OFFSET [--all]
# Exit status: 0 all equal, 1 differences (printed), 2 usage.

import hashlib
import json
import subprocess
import sys


def where(off):
    """OFFSET "auto": the tool finds the ReFS partition (spec 006)"""
    return [] if off == "auto" else ["--offset", str(off)]


def run(cat, image, off, path, opt):
    return subprocess.run([cat] + where(off) + opt + [image, path],
                          capture_output=True, timeout=120)


def main():
    if len(sys.argv) not in (5, 6) or \
            (len(sys.argv) == 6 and sys.argv[5] != "--all"):
        print("usage: refs-cat-check.py REFS_CAT MANIFEST IMAGE OFFSET|auto [--all]")
        return 2
    cat, mpath, image, off = sys.argv[1:5]
    every = len(sys.argv) == 6
    m = json.load(open(mpath, encoding="utf-8"))
    excl = set(m.get("excluded", []))
    checks = []
    files = [e for e in m["entries"]
             if e["path"].split("/")[0] not in excl]
    for i, e in enumerate(files):
        if e["type"] == "file" and e.get("sha256") and not every and \
                (i < 10 or i % 500 == 0 or e.get("features")):
            checks.append((e["path"], [], e["size"], e["sha256"]))
        for s in e.get("streams") or []:
            if not s.get("sha256"):
                continue
            opt = "--snapshot" if s.get("type") == "$SNAPSHOT" else "--stream"
            checks.append((e["path"], [opt, s["name"]], s["size"],
                           s["sha256"]))
    bad = 0
    if every:
        want = {e["path"]: e["sha256"] for e in files
                if e["type"] == "file" and e.get("sha256")}
        r = subprocess.run([cat] + where(off) + ["--sha256", image] +
                           sorted(want), capture_output=True, timeout=600)
        got = {}
        for line in r.stdout.decode("utf-8", "replace").splitlines():
            h, _, p = line.partition("  ")
            got[p] = h
        for p in sorted(want):
            if got.get(p) != want[p]:
                bad += 1
                if bad <= 3:
                    print(f"refs-cat-check: {p}: {got.get(p, 'failed')}")
        print(f"refs-cat-check: all {len(want)} files hashed in one call")
    for n, (path, opt, size, sha) in enumerate(checks):
        raw = n % 5 == 0
        r = run(cat, image, off, path, opt if raw else opt + ["--sha256"])
        if raw:
            got = hashlib.sha256(r.stdout).hexdigest()
            ok = r.returncode == 0 and len(r.stdout) == size and got == sha
        else:
            ok = r.returncode == 0 and r.stdout.decode().strip() == sha
        if not ok:
            bad += 1
            if bad <= 3:
                print(f"refs-cat-check: {path} {' '.join(opt)}: exit "
                      f"{r.returncode} {r.stderr.decode().strip()[:120]}")
    print(f"refs-cat-check: {len(checks)} checked, {bad} different")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
