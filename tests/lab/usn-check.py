#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""usn-check: refs-usn against Windows' own change journal (spec 027).

For every stepNN.raw of the given capture directories that has a
stepNN.usn.csv (fsutil usn readjournal ... csv, written by the lab right
after the capture), runs `refs-usn --json` and compares record by record:
USN, name, reason, time (to the second), attributes, file and parent ID,
source info, version and record length; and the journal's end against
fsutil's Next USN. Where a stepNN.manifest.json is next to it (the lab's
file list, with each file's ID), the path refs-usn gives in the last
record of every live file (folder and name) must be its path, and a
folder named from the journal (deleted since) must be a folder of an
earlier step's manifest. Prints one line per step and a summary; exit 0 only
when every step matches.

Usage: usn-check.py [--tool PATH] DIR...
"""
import argparse
import csv
import datetime
import io
import json
import pathlib
import subprocess
import sys

FILETIME_UNIX = 116444736000000000


def read_csv(path):
    """fsutil's header lines and records (keyed by USN)"""
    text = path.read_text(encoding="utf-8-sig", errors="replace")
    head, recs = {}, {}
    lines = text.splitlines()
    for i, line in enumerate(lines):
        if line.startswith("Usn,"):
            break
        if ":" in line:
            k, v = line.split(":", 1)
            head[k.strip()] = v.strip()
    else:
        return head, recs
    for row in csv.DictReader(io.StringIO("\n".join(lines[i:]))):
        if not row.get("Usn", "").strip().isdigit():
            continue
        recs[int(row["Usn"])] = row
    return head, recs


def fsutil_time(s):
    return datetime.datetime.strptime(s, "%m/%d/%Y %H:%M:%S")


def compare(rec, row):
    """the fields that differ, as text"""
    bad = []

    def chk(what, ours, theirs):
        if ours != theirs:
            bad.append(f"{what}: {ours!r} != {theirs!r}")

    chk("name", rec["name"], row["File name"])
    chk("reason", rec["reason"], int(row["Reason #"], 16))
    chk("attributes", rec["attributes"], int(row["File attributes #"], 16))
    chk("file id", rec["file_id"], row["File ID"].lower())
    chk("parent id", rec["parent_id"], row["Parent file ID"].lower())
    chk("source", rec["source"], int(row["Source info #"], 16))
    chk("version", rec["version"], int(row["Major version"]))
    chk("minor", rec["minor"], int(row["Minor version"]))
    chk("length", rec["length"], int(row["Record length"]))
    ft = rec["filetime"]
    ours = datetime.datetime(1970, 1, 1) + datetime.timedelta(
        seconds=(ft - FILETIME_UNIX) // 10000000)
    theirs = fsutil_time(row["Time stamp"])
    # fsutil prints local time; the lab VMs run on UTC (allow whole hours
    # in case one does not)
    delta = abs((ours - theirs).total_seconds())
    if delta % 3600 > 1 and 3600 - delta % 3600 > 1:
        chk("time", ours.isoformat(), theirs.isoformat())
    return bad


def manifest_ids(path):
    """file ID (as Windows prints a FILE_ID_128) -> path, from the lab's
    manifest (file_id: 8 bytes volume serial, then the 16-byte ID)"""
    m = json.loads(path.read_text(encoding="utf-8"))
    ids = {}
    for e in m.get("entries", []):
        fid = e.get("file_id") or ""
        if len(fid) != 48:
            continue
        b = bytes.fromhex(fid[16:])
        ids[b[::-1].hex()] = e["path"]
    return ids


def check_paths(ours, manp):
    """the last record of every live file names it where it is"""
    ids = manifest_ids(manp)
    last = {}
    for r in ours:
        last[r["file_id"]] = r
    bad = []
    for fid, path in ids.items():
        r = last.get(fid)
        if r is None:   # not changed while the journal was on
            continue
        got = "/".join(x for x in (r["folder"], r["name"]) if x)
        if got != path:
            bad.append(f"path of {fid}: {got!r} != {path!r}")
    return bad, len(ids)


def earlier_dirs(manp):
    """the folders of this and the earlier steps' manifests (stepNN in the
    name; the same prefix)"""
    name = manp.name
    i = name.rindex("step")
    prefix, num = name[:i], int(name[i + 4:i + 6])
    dirs = set()
    for m in manp.parent.glob(prefix + "step*.manifest.json"):
        n = int(m.name[len(prefix) + 4:len(prefix) + 6])
        if n > num:
            continue
        man = json.loads(m.read_text(encoding="utf-8"))
        dirs |= {e["path"] for e in man.get("entries", [])
                 if e.get("type") == "dir"}
    return dirs


def check_gone(ours, manp):
    """folders named from the journal existed in an earlier step"""
    gone = {r["folder"] for r in ours if r.get("folder_from_journal")}
    if not gone:
        return []
    dirs = earlier_dirs(manp)
    return [f"folder from the journal {g!r} in no manifest"
            for g in sorted(gone) if g not in dirs]


def check_step(tool, raw, csvp):
    head, recs = read_csv(csvp)
    p = subprocess.run([tool, "--json", str(raw)], capture_output=True,
                       text=True, errors="replace")
    inactive = "journal is not active" in csvp.read_text(
        encoding="utf-8-sig", errors="replace")
    if inactive:        # fsutil usn deletejournal: no journal either way
        if p.returncode == 1 and "has no change journal" in p.stderr:
            return [], 0
        return [f"fsutil: no journal; refs-usn exit {p.returncode}"], 0
    if p.returncode:
        return [f"refs-usn exit {p.returncode}: {p.stderr.strip()}"], 0
    ours = [json.loads(line) for line in p.stdout.splitlines() if line]
    bad = []
    first = int(head.get("First USN", "0"))
    nxt = int(head.get("Next USN", "0"))
    # fsutil lists the records from First USN on; ours may also show older
    # ones still in the stream before it
    seen = {r["usn"]: r for r in ours if r["usn"] >= first}
    for usn, row in sorted(recs.items()):
        r = seen.pop(usn, None)
        if r is None:
            bad.append(f"USN {usn}: missing")
            continue
        bad += [f"USN {usn}: {b}" for b in compare(r, row)]
    for usn in sorted(seen):
        if usn < nxt:
            bad.append(f"USN {usn}: not in fsutil's journal")
    # records past Next USN: written after fsutil ran (the capture is
    # taken after it) are fine; report them only as a count
    late = sum(1 for u in seen if u >= nxt)
    end = max((r["usn"] + r["length"] for r in ours if r["usn"] < nxt),
              default=first)
    if recs and end != nxt:
        bad.append(f"journal end {end} != fsutil Next USN {nxt}")
    manp = csvp.with_name(csvp.name.replace(".usn.csv", ".manifest.json"))
    if manp.exists():
        bad += check_paths(ours, manp)[0]
        bad += check_gone(ours, manp)
    return bad, late


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tool", default=str(
        pathlib.Path(__file__).resolve().parents[2] /
        "userspace/build/refs-usn"))
    ap.add_argument("dirs", nargs="+")
    a = ap.parse_args()
    steps = fails = 0
    for d in a.dirs:
        for csvp in sorted(pathlib.Path(d).glob("*.usn.csv")):
            raw = csvp.with_name(csvp.name.replace(".usn.csv", ".raw"))
            if not raw.exists():
                continue
            steps += 1
            bad, late = check_step(a.tool, raw, csvp)
            n = len(read_csv(csvp)[1])
            tag = f"{raw.parent.name}/{raw.name}"
            extra = f", {late} later" if late else ""
            if bad:
                fails += 1
                print(f"FAIL {tag}: {len(bad)} differences ({n} records{extra})")
                for b in bad[:10]:
                    print(f"     {b}")
            else:
                print(f"ok   {tag}: {n} records{extra}")
    print(f"usn-check: {steps - fails}/{steps} steps match")
    return 0 if steps and not fails else 1


if __name__ == "__main__":
    sys.exit(main())
