#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""extract-damage.py - refs-extract on a copy of a lab image with one
integrity file damaged (spec 006 T010, FR-022, US2 scenario 2).

The first integrity file of at least three units (manifest attribute
integrity_stream) is read with refs-cat; in a sparse copy of the image
every occurrence of its first 4 KiB gets one byte flipped (test tooling,
no format knowledge: the copy is found by its content). refs-extract of
the whole volume must then exit 1, report exactly that file (checksum
mismatch), leave no file at its path, extract everything else, and with
--keep-partial leave NAME.partial holding the bytes before the damaged
unit. With --fuse REFS_FUSE the damaged copy is also mounted (spec 007
T008): reading the damaged file fails with EIO, every other file reads
equal to the manifest, and the daemon exits cleanly without a sanitizer
report. The cached image is only read.

With --copy-only only WORKDIR/damaged.img is made and the damaged file's
path printed (the kernel test VM mounts that copy, spec 008 T008).

usage: extract-damage.py [--fuse REFS_FUSE] [--copy-only] REFS_CAT REFS_EXTRACT IMAGE
                         MANIFEST WORKDIR
Exit status: 0 as expected, 1 not, 2 usage or no integrity file.
"""
import errno
import hashlib
import json
import mmap
import os
import shutil
import subprocess
import sys
import time

BLOCK = 4096


def fuse_check(fuse, copy, man, path, work, nocsum=False):
    """The damaged copy mounted: only @path fails, with EIO; with nocsum
    (spec 009 FR-041) it reads as stored, only its content differs"""
    m = os.path.join(work, "mnt")
    os.makedirs(m, exist_ok=True)
    log = open(os.path.join(work, "fuse.log"), "w+")
    d = subprocess.Popen([fuse, "-f"] + (["-o", "nocsum"] if nocsum else []) +
                         [copy, m], stderr=log)
    for _ in range(200):
        if os.path.ismount(m) or d.poll() is not None:
            break
        time.sleep(0.05)
    bad = 0
    if not os.path.ismount(m):
        print("extract-damage: refs-fuse did not mount the copy")
        d.kill()
        return 1
    for e in man["entries"]:
        if e["type"] != "file" or not e.get("sha256"):
            continue
        try:
            with open(os.path.join(m, e["path"]), "rb") as f:
                h = hashlib.sha256(f.read()).hexdigest()
            if e["path"] == path and nocsum:
                if h == e["sha256"]:
                    print(f"extract-damage: fuse: nocsum: {path} reads like the undamaged file")
                    bad += 1
            elif e["path"] == path:
                print(f"extract-damage: fuse: {path} read without an error")
                bad += 1
            elif h != e["sha256"]:
                print(f"extract-damage: fuse: {e['path']} differs")
                bad += 1
        except OSError as err:
            if e["path"] != path or err.errno != errno.EIO or nocsum:
                print(f"extract-damage: fuse: {e['path']}: {err}")
                bad += 1
    subprocess.run(["fusermount3", "-u", m])
    try:
        rc = d.wait(timeout=20)
    except subprocess.TimeoutExpired:
        d.kill()
        rc = -1
    log.seek(0)
    text = log.read()
    if rc != 0 or "Sanitizer" in text or "runtime error:" in text:
        print(f"extract-damage: fuse: daemon exit {rc}, {text[-300:]!r}")
        bad += 1
    if not bad and nocsum:
        print(f"extract-damage: fuse: nocsum: {path} reads as stored, the rest equal")
    elif not bad:
        print(f"extract-damage: fuse: only {path} fails (EIO), the rest reads")
    return bad


def main():
    args = sys.argv[1:]
    fuse = None
    copy_only = False
    if args[:1] == ["--fuse"] and len(args) > 1:
        fuse = args[1]
        args = args[2:]
    if args[:1] == ["--copy-only"]:
        copy_only = True
        args = args[1:]
    if len(args) != 5:
        print("usage: extract-damage.py [--fuse REFS_FUSE] [--copy-only] REFS_CAT REFS_EXTRACT IMAGE MANIFEST WORKDIR")
        return 2
    cat, ext, image, mpath, work = args
    man = json.load(open(mpath, encoding="utf-8-sig"))
    cs = man["volume"]["cluster_size"]
    unit = 4096 if cs == 4096 else 16384
    cand = [e for e in man["entries"] if e["type"] == "file" and
            "integrity_stream" in (e.get("attributes") or []) and
            e["size"] >= 3 * unit]
    if not cand:
        print("extract-damage: no integrity file in the manifest")
        return 2
    path = sorted(cand, key=lambda e: e["path"])[0]["path"]
    head = subprocess.run([cat, image, path], capture_output=True,
                          check=True).stdout[:BLOCK]
    copy = os.path.join(work, "damaged.img")
    if os.path.lexists(copy):
        os.unlink(copy)
    subprocess.run(["cp", "--sparse=always", image, copy], check=True)
    os.chmod(copy, 0o600)              # the cache is read-only
    hits = 0
    with open(copy, "r+b") as f, mmap.mmap(f.fileno(), 0) as m:
        at = m.find(head)
        while at >= 0:
            m[at + 100] ^= 0xFF
            hits += 1
            at = m.find(head, at + 1)
    if not hits:
        print(f"extract-damage: the data of {path} was not found in the copy")
        return 1
    if copy_only:
        print(path)
        return 0
    bad = 0
    # (keep, a NAME.partial already there: review finding 18, never replaced)
    for keep, pre in ((False, False), (True, False), (True, True)):
        dest = os.path.join(work, "x-keep" if keep else "x")
        marker = b"a file of the user's, not to be replaced\n"
        if pre:
            os.makedirs(os.path.dirname(os.path.join(dest, path)) or dest,
                        exist_ok=True)
            with open(os.path.join(dest, path) + ".partial", "wb") as f:
                f.write(marker)
        r = subprocess.run([ext] + (["--keep-partial"] if keep else []) +
                           [copy, "/", dest], capture_output=True)
        err = r.stderr.decode("utf-8", "replace").splitlines()
        fails = [ln for ln in err if ": offset " in ln]
        if r.returncode != 1 or len(fails) != 1 or \
                not fails[0].startswith(f"refs-extract: {path}: offset ") or \
                "checksum mismatch" not in fails[0]:
            print(f"extract-damage: keep={keep}: exit {r.returncode}, "
                  f"messages {err[:3]}")
            bad += 1
        target = os.path.join(dest, path)
        if os.path.lexists(target):
            print(f"extract-damage: {path} was left behind")
            bad += 1
        partial = target + ".partial"
        if pre:
            with open(partial, "rb") as f:
                if f.read() != marker:
                    print(f"extract-damage: {path}.partial of the user replaced")
                    bad += 1
            if "a .partial exists" not in fails[0] if fails else True:
                print(f"extract-damage: no word of the existing .partial: {err[:2]}")
                bad += 1
        elif keep and (not os.path.exists(partial) or
                       os.path.getsize(partial) % unit):
            print(f"extract-damage: {path}.partial missing or not whole units")
            bad += 1
        if not keep and os.path.lexists(partial):
            print(f"extract-damage: {path}.partial without --keep-partial")
            bad += 1
        shutil.rmtree(dest)
    if fuse:
        bad += fuse_check(fuse, copy, man, path, work)
        bad += fuse_check(fuse, copy, man, path, work, nocsum=True)
    os.unlink(copy)
    if not bad:
        print(f"extract-damage: {path} reported and removed "
              f"({hits} copies of its first block damaged)")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
