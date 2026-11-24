#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""mutate.py - seeded damage to a ReFS volume image for the kernel campaign
(spec 010 T003). The same base and seed always give the same image.

The copy is sparse (every all-zero 64 KiB block a hole), so large lab
images cost only their data. Targets: the boot sector (VBR) and its backup
in the last sector, and the metadata pages, found at 4 KiB boundaries by
their signature SUPB, CHKP or MSB+ (F-BTREE-001); their 0x50-byte common
header (F-BTREE-013) and the start of the page body get most mutations.
Kinds: bit flip, random byte, boundary integer (u16/u32/u64: 0, 1, -1,
max, a power of two, the old value +-1), splice (bytes copied from another
page), zeroed range.

usage: mutate.py BASE SEED OUTPUT
Prints one JSON line: the seed, the base, and every mutation (kind,
offset, length), so a finding can be reproduced and minimised.
"""
import json
import os
import random
import sys

SIGS = (b"SUPB", b"CHKP", b"MSB+")
ALIGN = 4096
SECTOR = 512
KINDS = ("flip", "byte", "int", "splice", "zero")


def extents(fd, size):
    """The data extents of a file: (offset, length)"""
    off = 0
    while off < size:
        try:
            start = os.lseek(fd, off, os.SEEK_DATA)
        except OSError:
            return
        end = os.lseek(fd, start, os.SEEK_HOLE)
        yield start, end - start
        off = end


BLOCK = 1 << 16


def sparse_copy(src, dst):
    """Copy @src to @dst with every all-zero 64 KiB block left as a hole
    (the lab images are not sparse themselves); return the data blocks
    as (offset, length)"""
    size = os.path.getsize(src)
    out = []
    zero = bytes(BLOCK)
    with open(src, "rb") as fi, open(dst, "wb") as fo:
        fo.truncate(size)
        fd = fi.fileno()
        # the extents first, then positional reads: SEEK_DATA/SEEK_HOLE
        # move the descriptor's offset under a buffered reader, which then
        # read the wrong bytes (lost data on sparse bases, 2026-11-23)
        for start, length in list(extents(fd, size)):
            pos = start
            while pos < start + length:
                b = os.pread(fd, min(BLOCK, start + length - pos), pos)
                if not b:
                    break
                if b != zero[:len(b)]:
                    fo.seek(pos)
                    fo.write(b)
                    if out and out[-1][0] + out[-1][1] == pos:
                        out[-1] = (out[-1][0], out[-1][1] + len(b))
                    else:
                        out.append((pos, len(b)))
                pos += len(b)
    return size, out


def find_pages(path, data):
    """Offsets of metadata pages (signature at a 4 KiB boundary)"""
    pages = []
    with open(path, "rb") as f:
        for start, length in data:
            first = (start + ALIGN - 1) // ALIGN * ALIGN
            for off in range(first, start + length, ALIGN):
                f.seek(off)
                sig = f.read(4)
                if sig in SIGS:
                    pages.append((off, sig))
    return pages


def pick_page(rnd, pages):
    """A page to damage: a B+ tree page (MSB+: directories, records, data)
    85 % of the time, the superblocks and checkpoints otherwise"""
    tree = [o for o, sig in pages if sig == b"MSB+"]
    other = [o for o, sig in pages if sig != b"MSB+"]
    if tree and (not other or rnd.random() < 0.85):
        return rnd.choice(tree)
    return rnd.choice(other)


def pick_target(rnd, size, pages):
    """An offset to damage: VBR 5 %, page header 45 %, page body 40 %,
    anywhere 10 % (a damaged VBR stops the mount before anything else is
    read, so it gets a small share)"""
    r = rnd.random()
    if r < 0.05 or not pages:
        base = 0 if rnd.random() < 0.7 else size - SECTOR
        return base + rnd.randrange(SECTOR)
    if r < 0.5:
        return pick_page(rnd, pages) + rnd.randrange(0x50)
    if r < 0.9:
        return pick_page(rnd, pages) + 0x50 + rnd.randrange(ALIGN - 0x50)
    return rnd.randrange(size)


def mutate(path, size, pages, rnd):
    log = []
    n = rnd.randint(1, 6)
    with open(path, "r+b") as f:
        for _ in range(n):
            kind = rnd.choice(KINDS)
            off = min(pick_target(rnd, size, pages), size - 8)
            f.seek(off)
            old = f.read(8)
            if kind == "flip":
                b = bytes([old[0] ^ (1 << rnd.randrange(8))])
            elif kind == "byte":
                b = bytes([rnd.randrange(256)])
            elif kind == "int":
                w = rnd.choice((2, 4, 8))
                cur = int.from_bytes(old[:w], "little")
                v = rnd.choice((0, 1, (1 << 8 * w) - 1, (1 << (8 * w - 1)) - 1,
                                1 << rnd.randrange(8 * w), cur + 1, cur - 1))
                b = (v % (1 << 8 * w)).to_bytes(w, "little")
            elif kind == "splice":
                ln = rnd.randint(8, 64)
                src = pick_page(rnd, pages) + rnd.randrange(ALIGN - ln) if pages \
                    else rnd.randrange(size - ln)
                f.seek(src)
                b = f.read(ln)
                off = min(off, size - len(b))
            else:
                b = bytes(rnd.randint(1, 32))
                off = min(off, size - len(b))
            f.seek(off)
            f.write(b)
            log.append({"kind": kind, "off": off, "len": len(b)})
    return log


def main():
    if len(sys.argv) != 4:
        print(__doc__.split("usage:")[1].split("\n")[0].strip(), file=sys.stderr)
        return 2
    base, seed, out = sys.argv[1], int(sys.argv[2], 0), sys.argv[3]
    rnd = random.Random(seed)
    size, data = sparse_copy(base, out)
    # a fixed VHD ends in a 512-byte footer that is not part of the disk:
    # damage there only makes QEMU refuse the image
    if base.endswith(".vhd"):
        size -= SECTOR
    pages = find_pages(out, data)
    log = mutate(out, size, pages, rnd)
    print(json.dumps({"seed": seed, "base": os.path.basename(base),
                      "pages": len(pages), "mutations": log}))
    return 0


if __name__ == "__main__":
    sys.exit(main())
