#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""mkseed-img.py - seeds for fuzz_img (spec 021 T007).

Turns small image files (VHDX, VHD, qcow2 made with qemu-img from invented
data) into fuzz_img's sparse input: 4 bytes file size, then for every
non-zero 512-byte piece 4 bytes offset, 2 bytes length and the bytes
(neighbouring pieces merged up to 65535 bytes).

Usage: fuzz/mkseed-img.py OUTDIR IMAGE...
"""
import os
import struct
import sys

MAX_FILE = 16 << 20


def seed(path):
    data = open(path, 'rb').read()
    if len(data) >= MAX_FILE:
        raise SystemExit(f'{path}: larger than 16 MiB')
    out = bytearray(struct.pack('<I', len(data)))
    i = 0
    while i < len(data):
        if not any(data[i:i + 512]):
            i += 512
            continue
        start = i
        while (i < len(data) and any(data[i:i + 512]) and
               i + 512 - start <= 65535):
            i += 512
        end = min(i, len(data))
        out += struct.pack('<IH', start, end - start) + data[start:end]
    return bytes(out)


def main():
    if len(sys.argv) < 3:
        raise SystemExit(__doc__)
    outdir = sys.argv[1]
    os.makedirs(outdir, exist_ok=True)
    for p in sys.argv[2:]:
        name = os.path.join(outdir, 'seed-' + os.path.basename(p))
        with open(name, 'wb') as f:
            f.write(seed(p))
        print(name, os.path.getsize(name))


if __name__ == '__main__':
    main()
