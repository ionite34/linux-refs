#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""log-check.py - refs-log on a volume that was not shut down cleanly,
against the writer's journal (release 1.5 F3, spec 026; cache/unclean,
EXP-044 to EXP-046, F-LOG-007).

Every path whose last confirmed state at the capture moment is newer than
the state the newest checkpoint shows (EXPECTED's observed_state_seq) must
be named by a record of the replay window. The capture moment comes from
the image's meta.json: the power-off for a "cut" capture; for a "live"
snapshot the start of the snapshot, and paths whose last state falls while
the snapshot was being taken are not counted (they may or may not be in
it). A path is named by a record of the window: its file name in a table
path, or as the new name of a rename. F-LOG-007 found one miss at most per capture (a rename at the
moment of the cut); MAX_MISSES (default 1) allows that. Every record must
be after the checkpoint (without --all).

usage: log-check.py REFS_LOG IMAGE EXPECTED [MAX_MISSES]
Exit status: 0 as expected, 1 differences (printed), 2 usage.
"""
import json
import os
import subprocess
import sys


def moments(meta):
    """(sure, unsure): states up to sure are in the capture; states
    between sure and unsure may or may not be (HH:MM:SS.fff, UTC)"""
    t = {}
    for ln in meta.get("host_times_utc", []):
        hhmm, _, what = ln.removeprefix("== ").partition("Z host: ")
        t[what] = hhmm
    if meta.get("stage") == "live":
        return t["live snapshot"], t["live snapshot taken"]
    return t["power off"], t["power off"]


def hms(iso):
    return iso.split("T")[1].rstrip("Z")[:12] if iso else "00:00:00.000"


def changed_after(v, sure, unsure):
    """the path's last confirmed state at the capture is not the one the
    checkpoint shows; None when the capture moment leaves it open"""
    states = sorted(v["states"], key=lambda s: s["seq"])
    if any(sure < hms(s["time"]) <= unsure for s in states if s["time"]):
        return None
    states = [s for s in states if not s["time"] or hms(s["time"]) <= sure]
    last = states[-1]["sha256"] if states else None  # none yet: absent
    obs = v["observed_state_seq"]
    if obs is None:
        return last is not None   # it exists at the capture, not then
    shown = [s for s in states if s["seq"] == obs]
    return bool(shown) and shown[0]["sha256"] != last


def main():
    if len(sys.argv) not in (4, 5):
        print("usage: log-check.py REFS_LOG IMAGE EXPECTED [MAX_MISSES]")
        return 2
    tool, image, epath = sys.argv[1:4]
    max_miss = int(sys.argv[4]) if len(sys.argv) == 5 else 1
    exp = json.load(open(epath, encoding="utf-8"))
    meta = json.load(open(epath.replace(".expected.json", ".meta.json"),
                          encoding="utf-8"))
    sure, unsure = moments(meta)
    r = subprocess.run([tool, "--json", image], capture_output=True,
                       timeout=600)
    if r.returncode:
        print("refs-log failed:", r.stderr.decode("utf-8", "replace")[-300:])
        return 1
    recs = [json.loads(ln) for ln in r.stdout.decode("utf-8").splitlines()]
    text = "\n".join(x["path"] + " " + x["detail"] for x in recs)
    bad = sum(1 for x in recs if not x["after_checkpoint"])
    if bad:
        print(f"{bad} records reported before the checkpoint without --all")
    want = [p for p, v in exp["paths"].items()
            if changed_after(v, sure, unsure)]
    miss = [p for p in want
            if f'"{os.path.basename(p.replace(chr(92), "/"))}"' not in text]
    for p in miss[:5]:
        print(f"{p}: changed after the checkpoint, not in the log's records")
    print(f"{len(recs)} records; {len(want)} paths changed after the "
          f"checkpoint, {len(want) - len(miss)} named, {len(miss)} not")
    return 1 if bad or len(miss) > max_miss else 0


if __name__ == "__main__":
    sys.exit(main())
