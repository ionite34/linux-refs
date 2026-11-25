#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""extract-check.py - a tree written by refs-extract against the image's
manifest (spec 006 T010, FR-091, SC-002).

Per manifest entry (the manifest's excluded top-level folders skipped):
files with their size and SHA-256, directories, symlinks and junctions
with the target refs-extract must write (FR-023: relative targets with /
for \\, absolute targets on DRIVE rewritten relative to the link, others
as stored), the last-write time of every entry (FILETIME to ns), hard
link groups as one inode, and with --streams every named stream at
DEST/.refs-streams/<path>/<name> (a directory's own at
DEST/.refs-streams/<path>/:/<name>, spec 009), and with --eas PREFIX every
extended attribute as the xattr PREFIX<NAME> (spec 015: system.refs_ea.
through the mounts, user.refs_ea. from refs-extract --xattrs), byte for
byte, and no other xattr with that prefix; with --snapshots every stream
snapshot of a file at DEST/.refs-streams/<path>/:snapshots/<name> (spec
014), without it no ":snapshots" folder. Nothing else may be in DEST.
Test tooling only.

usage: extract-check.py [--driveletter X] [--streams] [--snapshots]
                        [--eas PREFIX] MANIFEST DEST
Exit status: 0 equal, 1 differences (printed), 2 usage.
"""
import argparse
import hashlib
import json
import os
import re
import stat
import sys

FILETIME_UNIX = 116444736000000000
STREAM_DIR = ".refs-streams"


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    return h.hexdigest()


def want_target(path, sub, relative, drive):
    """The symlink text refs-extract writes for this link (FR-023)"""
    if relative:
        return sub.replace("\\", "/")
    m = re.match(r"^\\\?\?\\([A-Za-z]):(\\(.*))?$", sub)
    if drive and m and m.group(1).upper() == drive:
        rest = (m.group(3) or "").replace("\\", "/")
        return "../" * path.count("/") + (rest or ".")
    return sub


AF_UNIX = 0x80000023   # F-REC-088, F-REC-090


def normalize(entries):
    """Type "reparse" (reparse points other than links) as file or dir"""
    for e in entries:
        if e["type"] == "reparse":
            kind = e.get("reparse_kind") or \
                ("dir" if "directory" in (e.get("attributes") or []) else "file")
            e["type"] = "dir" if kind == "dir" else "file"
            # Windows' AF_UNIX sockets are Linux sockets (spec 018)
            if kind != "dir" and int(str(e.get("reparse_tag") or 0), 0) == AF_UNIX:
                e["type"] = "socket"
            e["raw_reparse"] = e.get("reparse_buffer")
    return entries


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--driveletter")
    # spec 018: refs-extract skips sockets; a mount shows them
    ap.add_argument("--sockets", choices=("skipped", "shown"),
                    default="skipped")
    ap.add_argument("--streams", action="store_true")
    ap.add_argument("--snapshots", action="store_true")
    ap.add_argument("--eas")
    ap.add_argument("manifest")
    ap.add_argument("dest")
    a = ap.parse_args()
    drive = a.driveletter.upper()[0] if a.driveletter else None
    man = json.load(open(a.manifest, encoding="utf-8-sig"))
    excl = set(man.get("excluded", []))
    entries = normalize([e for e in man["entries"]
                         if e["path"].split("/")[0] not in excl])
    diffs = {}
    groups = {}

    def diff(kind, path, msg):
        diffs.setdefault(kind, []).append(f"{path}: {msg}")

    for e in entries:
        p = os.path.join(a.dest, e["path"])
        if e["type"] == "socket" and a.sockets == "skipped":
            if os.path.lexists(p):
                diff("socket", e["path"], "extracted, should be skipped")
            continue
        try:
            st = os.lstat(p)
        except OSError as err:
            diff("missing", e["path"], err.strerror)
            continue
        t = e["type"]
        if t == "socket":
            if not stat.S_ISSOCK(st.st_mode):
                diff("type", e["path"], "not a socket")
            continue
        if t in ("symlink", "junction"):
            if not stat.S_ISLNK(st.st_mode):
                diff("type", e["path"], "not a symlink")
                continue
            want = want_target(e["path"], e["link_substitute"],
                               e.get("link_relative"), drive)
            got = os.readlink(p)
            if got != want:
                diff("link", e["path"], f"want {want!r}, got {got!r}")
        elif t == "dir":
            if not stat.S_ISDIR(st.st_mode):
                diff("type", e["path"], "not a directory")
                continue
        else:
            if not stat.S_ISREG(st.st_mode):
                diff("type", e["path"], "not a regular file")
                continue
            if st.st_size != e["size"]:
                diff("size", e["path"], f"want {e['size']}, got {st.st_size}")
            elif e.get("sha256") and sha256(p) != e["sha256"]:
                diff("content", e["path"], "SHA-256 differs")
            if e.get("hardlink_group"):
                groups.setdefault(e["hardlink_group"], set()).add(
                    (st.st_dev, st.st_ino))
        lw = e["times"]["last_write"]
        if lw is not None and st.st_mtime_ns != (lw - FILETIME_UNIX) * 100:
            diff("last_write", e["path"],
                 f"want {(lw - FILETIME_UNIX) * 100}, got {st.st_mtime_ns}")
        if a.eas:
            want = {x["name"].upper(): bytes.fromhex(x["value"])
                    for x in e.get("eas") or []}
            try:
                names = [n for n in os.listxattr(p, follow_symlinks=False)
                         if n.startswith(a.eas)]
                got = {n[len(a.eas):]: os.getxattr(p, n, follow_symlinks=False)
                       for n in names}
            except OSError as err:
                got = {"(error)": err.strerror.encode()}
            if got != want:
                diff("ea", e["path"],
                     f"want {sorted(want)}, got {sorted(got)}"
                     if set(got) != set(want) else "a value differs")
        if a.streams:
            for s in e.get("streams") or []:
                if s.get("type") == "$SNAPSHOT":
                    continue
                own = ":" if e["type"] == "dir" else ""   # spec 009
                sp = os.path.join(a.dest, STREAM_DIR, e["path"], own, s["name"])
                try:
                    ok = os.path.getsize(sp) == s["size"] and \
                        (not s.get("sha256") or sha256(sp) == s["sha256"])
                except OSError:
                    ok = False
                if not ok:
                    diff("stream", e["path"], s["name"])
        if a.snapshots and e["type"] != "dir":
            for s in e.get("streams") or []:
                if s.get("type") != "$SNAPSHOT":
                    continue
                sp = os.path.join(a.dest, STREAM_DIR, e["path"], ":snapshots",
                                  s["name"])
                try:
                    ok = os.path.getsize(sp) == s["size"] and \
                        (not s.get("sha256") or sha256(sp) == s["sha256"])
                except OSError:
                    ok = False
                if not ok:
                    diff("snapshot", e["path"], s["name"])
    if not a.snapshots:
        for root, dirs, _ in os.walk(os.path.join(a.dest, STREAM_DIR)):
            if ":snapshots" in dirs:
                diff("snapshots without --snapshots",
                     os.path.relpath(root, a.dest), ":snapshots")
    for g, inodes in sorted(groups.items()):
        if len(inodes) != 1:
            diff("hard link", g, f"{len(inodes)} inodes")

    known = {e["path"] for e in entries}
    for root, dirs, files in os.walk(a.dest):
        rel = os.path.relpath(root, a.dest)
        rel = "" if rel == "." else rel + "/"
        if not rel:
            dirs[:] = [d for d in dirs if d not in excl and d != STREAM_DIR]
            files = [f for f in files if f not in excl]
        for n in dirs + files:
            if rel + n not in known:
                diff("extra", rel + n, "not in the manifest")

    if not diffs:
        print(f"extract-check: {len(entries)} entries equal")
        return 0
    for kind, lines in sorted(diffs.items()):
        print(f"extract-check: {len(lines)} x {kind}")
        for line in lines[:3]:
            print(f"    {line}")
    return 1


if __name__ == "__main__":
    sys.exit(main())
