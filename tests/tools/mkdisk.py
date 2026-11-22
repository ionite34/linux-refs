#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""mkdisk.py - wrap volume images in a disk image for the tool tests.

Spec 006 T002. Writes a GPT or MBR disk (512- or 4096-byte sectors) with
one partition per --part, each starting on a 1 MiB boundary, optionally
with a damaged primary or both GPT copies, and optionally a fixed (or
dynamic, for the refusal) VHD footer. Layouts: UEFI GPT, classic MBR, VHD
footer (public specifications). Test tooling only; data is invented.

usage: mkdisk.py [--scheme gpt|mbr] [--sector 512|4096]
                 [--damage primary|both] [--vhd fixed|dynamic]
                 --part FILE|blank:BYTES [--part ...] OUT
"""
import argparse
import struct
import sys
import zlib

MIB = 1 << 20
NENT = 128
ESZ = 128
TYPE_DATA = bytes.fromhex("a2a0d0ebe5b9334487c068b6b72699c7")


def crc32(b):
    return zlib.crc32(b) & 0xFFFFFFFF


def gpt_copy(f, ss, nsect, lba, alt, ent_lba, parts):
    arr = bytearray(NENT * ESZ)
    for i, (start, size) in enumerate(parts):
        e = i * ESZ
        arr[e:e + 16] = TYPE_DATA
        arr[e + 16:e + 32] = bytes([i + 1]) + bytes(15)
        struct.pack_into("<QQ", arr, e + 0x20, start // ss,
                         (start + size) // ss - 1)
        name = "part%d" % (i + 1)
        arr[e + 0x38:e + 0x38 + 2 * len(name)] = name.encode("utf-16-le")
    h = bytearray(92)
    h[0:8] = b"EFI PART"
    struct.pack_into("<IIIIQQQQ16sQIII", h, 8, 0x10000, 92, 0, 0, lba, alt,
                     34, nsect - 34, bytes(range(16)), ent_lba, NENT, ESZ,
                     crc32(arr))
    struct.pack_into("<I", h, 0x10, crc32(h))
    f.seek(ent_lba * ss)
    f.write(arr)
    f.seek(lba * ss)
    f.write(h)


def vhd_footer(size, kind):
    ft = bytearray(512)
    ft[0:8] = b"conectix"
    struct.pack_into(">IIQI4sI4sQQI", ft, 8, 2, 0x10000,
                     0xFFFFFFFFFFFFFFFF if kind == "fixed" else 512, 0,
                     b"rbt ", 0x10000, b"Lnx ", size, size, 0)
    struct.pack_into(">I", ft, 0x3C, 2 if kind == "fixed" else 3)
    struct.pack_into(">I", ft, 0x40, ~sum(ft) & 0xFFFFFFFF)
    return ft


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--scheme", choices=("gpt", "mbr"), default="gpt")
    ap.add_argument("--sector", type=int, choices=(512, 4096), default=512)
    ap.add_argument("--damage", choices=("primary", "both"))
    ap.add_argument("--vhd", choices=("fixed", "dynamic"))
    ap.add_argument("--part", action="append", required=True)
    ap.add_argument("out")
    a = ap.parse_args()
    ss = a.sector

    srcs, parts, pos = [], [], MIB
    for p in a.part:
        if p.startswith("blank:"):
            data = None
            size = int(p[6:], 0)
        else:
            with open(p, "rb") as f:
                data = f.read()
            size = len(data)
        size = -(-size // MIB) * MIB
        srcs.append(data)
        parts.append((pos, size))
        pos += size
    disk = pos + MIB
    nsect = disk // ss

    with open(a.out, "wb") as f:
        f.truncate(disk)
        mbr = bytearray(512)
        if a.scheme == "gpt":
            struct.pack_into("<B3xII", mbr, 0x1BE + 4, 0xEE, 1,
                             min(nsect - 1, 0xFFFFFFFF))
        else:
            for i, (start, size) in enumerate(parts):
                struct.pack_into("<B3xII", mbr, 0x1BE + 16 * i + 4, 0x07,
                                 start // ss, size // ss)
        mbr[510:512] = b"\x55\xaa"
        f.seek(0)
        f.write(mbr)
        if a.scheme == "gpt":
            arr_sect = -(-NENT * ESZ // ss)
            gpt_copy(f, ss, nsect, 1, nsect - 1, 2, parts)
            gpt_copy(f, ss, nsect, nsect - 1, 1, nsect - 1 - arr_sect, parts)
            bad = [] if not a.damage else \
                [1] if a.damage == "primary" else [1, nsect - 1]
            for lba in bad:
                f.seek(lba * ss + 0x30)    # inside the header CRC range
                f.write(b"\xff")
        for data, (start, _) in zip(srcs, parts):
            if data:
                f.seek(start)
                f.write(data)
        if a.vhd:
            f.seek(disk)
            f.write(vhd_footer(disk, a.vhd))
    return 0


if __name__ == "__main__":
    sys.exit(main())
