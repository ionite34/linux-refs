#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""unclean-check.py - a volume that was not shut down cleanly, read with
refs-cat, against the states its guest confirmed (F-CKPT-046,
F-CKPT-047; cache/unclean, EXP-044 to EXP-046).

For every path in EXPECTED: what refs-cat reads (content or absent) must be
one complete confirmed state of that path (never a mix; a name created
during the run was absent before its first state), and exactly the state
the documented rules read (observed_state_seq; null = absent).

With --older (release 1.5 F1, F-CKPT-049) the volume is read as of its
older checkpoint: every path must still be one complete confirmed state,
never a later one than the newest checkpoint gives (an earlier one is
expected where the writer was busy); how many paths are earlier is
printed.

usage: unclean-check.py [--older] REFS_CAT IMAGE EXPECTED
Exit status: 0 all paths as expected, 1 differences (printed), 2 usage.
"""
import json
import subprocess
import sys


def main():
    args = sys.argv[1:]
    older = args[:1] == ["--older"]
    if older:
        args = args[1:]
    if len(args) != 3:
        print("usage: unclean-check.py [--older] REFS_CAT IMAGE EXPECTED")
        return 2
    cat, image, epath = args
    opt = ["--checkpoint", "older"] if older else []
    exp = json.load(open(epath, encoding="utf-8"))
    paths = {p.replace("\\", "/"): v for p, v in exp["paths"].items()}
    r = subprocess.run([cat, "--sha256"] + opt + [image] + sorted(paths),
                       capture_output=True, timeout=600)
    got = {}
    for line in r.stdout.decode("utf-8", "replace").splitlines():
        h, _, p = line.partition("  ")
        got[p] = h
    # every path refs-cat did not hash must have been reported not found
    err = r.stderr.decode("utf-8", "replace").splitlines()
    missing = {ln.split(": ")[1] for ln in err if ln.endswith("not found (-2)")}
    # the reader's own report of an unclean 1.x volume (F-V1X-028) is
    # expected on these images; any other message counts
    other = [ln for ln in err if not ln.endswith("not found (-2)") and
             "was not shut down cleanly" not in ln]
    bad = 0
    for line in other:
        print("refs-cat: " + line)
        bad += 1
    present = absent = earlier = 0
    for p, v in sorted(paths.items()):
        states = {s["seq"]: s["sha256"] for s in v["states"]}
        # a name that did not exist in the base state was absent before
        # its first confirmed state (new files, rename targets)
        if 0 not in states:
            states[0] = None
        want = states.get(v["observed_state_seq"]) \
            if v["observed_state_seq"] is not None else None
        if p in got:
            have = got[p]
            present += 1
        elif p in missing:
            have = None
            absent += 1
        else:
            print(f"{p}: neither read nor reported missing")
            bad += 1
            continue
        if have not in states.values():
            print(f"{p}: {have} is none of the confirmed states")
            bad += 1
        elif older:
            # where the newest checkpoint shows content, the older one
            # never shows a later state (absence under the newest can
            # come from a later rename or delete: no order to check)
            seq = min(s for s, h in states.items() if h == have)
            newest = v["observed_state_seq"]
            if have is not None and newest is not None and seq > newest:
                print(f"{p}: state {seq} is later than the newest's {newest}")
                bad += 1
            elif have != want:
                earlier += 1
        elif have != want:
            print(f"{p}: read {have}, the rules give {want}")
            bad += 1
    note = f", {earlier} earlier than the newest" if older else ""
    print(f"{len(paths)} paths: {present} read, {absent} absent{note}, "
          f"{bad} wrong")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
