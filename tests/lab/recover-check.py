#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""recover-check.py - refs-recover on a stepped F2 capture against what
the RE track's markers show (release 1.5 F2, spec 025; cache/forensics,
EXP-140 to EXP-145, F-FOR-005, F-FOR-006).

For every file EXPECTED lists (deleted or renamed away up to that step):
  - a file refs-recover copies as complete or unverified must have the
    bytes of a confirmed state of its path (never wrong data);
  - a deleted file the markers show with a row (complete, partial,
    overwritten) must be found: by its path, or by its name under another
    path (lost+found, or an older name of a folder whose newer name did
    not survive; the row may then be an older state of the file); files
    only renamed away live on under their new name and are not searched;
  - a file the markers show complete must not be called overwritten or
    partial (that would hide intact data);
and refs-recover reports no file of the current tree.

usage: recover-check.py REFS_RECOVER IMAGE EXPECTED
Exit status: 0 as expected, 1 differences (printed), 2 usage.
"""
import hashlib
import json
import os
import subprocess
import sys
import tempfile


def main():
    if len(sys.argv) != 4:
        print("usage: recover-check.py REFS_RECOVER IMAGE EXPECTED")
        return 2
    tool, image, epath = sys.argv[1:4]
    exp = json.load(open(epath, encoding="utf-8"))
    files = {f["path"].replace("\\", "/"): f for f in exp["files"]}
    with tempfile.TemporaryDirectory() as tmp:
        dest = os.path.join(tmp, "out")
        r = subprocess.run([tool, image, dest], capture_output=True,
                           timeout=1800)
        if r.returncode:
            print("refs-recover failed:",
                  r.stderr.decode("utf-8", "replace")[-400:])
            return 1
        rep = [json.loads(ln) for ln in
               open(os.path.join(dest, "refs-recover.json"),
                    encoding="utf-8")]
        by_path = {x["path"]: x for x in rep}
        by_name = {}
        for x in rep:
            if x["path"] not in files:
                by_name.setdefault(os.path.basename(x["path"]),
                                   []).append(x)
        matched = set()
        bad = 0
        counts = {}
        for path, f in sorted(files.items()):
            x = by_path.get(path)
            if x is None:
                for c in by_name.get(os.path.basename(path), []):
                    if c["path"] not in matched:
                        x = c
                        break
            if x:
                matched.add(x["path"])
            want = f["via_outdated_rows"]
            got = x["status"] if x else "not found"
            counts[(want, got)] = counts.get((want, got), 0) + 1
            if x and got in ("complete", "unverified"):
                with open(os.path.join(dest, x["copied_to"]), "rb") as fh:
                    h = hashlib.sha256(fh.read()).hexdigest()
                ok = {s.lower() for s in f.get("confirmed_sha256") or []}
                ok.add((f.get("sha256") or "").lower())
                if h not in ok:
                    print(f"{path}: {got} but the bytes are no confirmed state")
                    bad += 1
            if want != "not_found" and not x and f["kind"] != "renamed":
                print(f"{path}: has a row ({want}) but was not found")
                bad += 1
            if want == "complete" and got in ("overwritten", "partial"):
                print(f"{path}: intact but reported {got}")
                bad += 1
        extra = [x["path"] for x in rep if x["path"] not in matched]
        for p in extra[:5]:
            print(f"{p}: reported but not deleted (current tree?)")
        bad += len(extra)
    summary = ", ".join(f"{w}->{g}: {n}" for (w, g), n in sorted(counts.items()))
    print(f"{len(files)} files ({summary}); {len(rep)} reported; {bad} wrong")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
