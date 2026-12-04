#!/usr/bin/env python3
"""Build a sparse sector pack (.shpak) from a Silent Hill disc image.

Dreamcast copy of n64_port/tools/mkdiscpack.py (origin/n64-port). The 616 MB
BIN does not fit a Dreamcast disc image next to the game, so the CDI carries
only the sectors the selected directories occupy, cooked to 2048-byte user
data, with an index that preserves the original LBAs so the game's file table
still resolves. dc_port/src/cd_dc.c reads it from /cd/DISC.PAK.

    python3 mkdiscpack.py "Silent Hill (USA).bin" DISC.PAK
    python3 mkdiscpack.py disc.bin DISC.PAK --dirs 1ST,ANIM,TIM,SND,MISC

XA cannot be included: Mode-2 Form-2 payloads (2324 bytes) do not survive the
2048-byte cooked form. That is step 6's problem.

Header and index are LITTLE-ENDIAN, the SH-4's order (the N64 tool writes
big-endian). Pack files hold disc data: they are never committed.
"""
import argparse
import os
import re
import struct
import sys

RAW_SECTOR = 2352
DATA_OFFSET = 24          # 12 sync + 3 addr + 1 mode + 8 subheader
DATA_SIZE = 2048
MAGIC = b"SHPK"
VERSION = 1
HEADER_FMT = "<4sIIIII"   # magic, version, runCount, sectorSize, dataOffset, reserved
HEADER_SIZE = struct.calcsize(HEADER_FMT)
RUN_FMT = "<III"          # startLba, count, sectorIndex

DEFAULT_DIRS = "1ST,ANIM,TIM,SND,MISC"


def load_filetable(path):
    """(startLba, sectors, topdir) for every entry in a filetable .inc."""
    text = open(path, encoding="utf-8", errors="replace").read()
    rows = re.findall(r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*(\d+)\s*,.*?//\s*(\S+)", text)
    if not rows:
        sys.exit(f"no entries parsed from {path}")
    return [(int(a, 16), int(b), p.split("/")[0], p) for a, b, p in rows]


def merge_runs(entries, wanted, files_re=None):
    """Union the LBA ranges of the wanted directories into sorted runs.

    The file table has entries that overlap and repeat -- the raw sum of file
    lengths is 323437 sectors against a disc extent of 249145 -- so unioning is
    not an optimisation, it is what stops the pack storing the same sector many
    times over.
    """
    spans = sorted((a, a + n) for a, n, d, path in entries
                   if n > 0 and (d in wanted or (files_re and files_re.search(path))))
    if not spans:
        sys.exit("no files matched the requested directories")

    runs = []
    for lo, hi in spans:
        if runs and lo <= runs[-1][1]:
            runs[-1][1] = max(runs[-1][1], hi)
        else:
            runs.append([lo, hi])
    return runs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bin", help="disc image (2352-byte raw sectors)")
    ap.add_argument("out", help="output .shpak")
    ap.add_argument("--filetable", default=None,
                    help="path to filetable.c.USA.inc (default: alongside this script's repo)")
    ap.add_argument("--files", default=None,
                    help="regex over full disc paths; matching files are "
                         "included IN ADDITION to --dirs (e.g. "
                         "'SND/(FIRST|MAP00|MEP0|.*KDT)')")
    ap.add_argument("--dirs", default=DEFAULT_DIRS,
                    help=f"comma-separated disc directories to include (default: {DEFAULT_DIRS})")
    args = ap.parse_args()

    ft = args.filetable
    if ft is None:
        here = os.path.dirname(os.path.abspath(__file__))
        ft = os.path.join(here, "..", "..", "src", "main", "filetable.c.USA.inc")
    ft = os.path.normpath(ft)

    wanted = {d.strip().upper() for d in args.dirs.split(",") if d.strip()}
    if "XA" in wanted:
        sys.exit("XA cannot be packed: Mode-2 Form-2 payloads do not fit the cooked form")

    entries = load_filetable(ft)
    files_re = re.compile(args.files) if args.files else None

    # ALL means every directory but XA (no topdir is literally named "ALL").
    if "ALL" in wanted:
        wanted = {d for _, _, d, _ in entries if d != "XA"}

    runs = merge_runs(entries, wanted, files_re)
    total = sum(hi - lo for lo, hi in runs)

    print(f"dirs      : {','.join(sorted(wanted))}")
    print(f"runs      : {len(runs)}")
    print(f"sectors   : {total}")
    print(f"pack size : {(DATA_SIZE + total * DATA_SIZE) / 1048576:.1f} MB")

    disc_sectors = os.path.getsize(args.bin) // RAW_SECTOR

    with open(args.bin, "rb") as src, open(args.out, "wb") as dst:
        index = []
        sector_index = 0
        for lo, hi in runs:
            index.append((lo, hi - lo, sector_index))
            sector_index += hi - lo

        # Data starts on a 2048-byte boundary: KOS's iso9660 only takes its
        # multi-sector DMA path for sector-aligned file positions, and a 36-byte
        # header made EVERY pack read fall back to one GD-ROM command per
        # sector (hundreds of ms per file in game).
        index_end = HEADER_SIZE + len(index) * 12
        data_offset = (index_end + DATA_SIZE - 1) // DATA_SIZE * DATA_SIZE
        dst.write(struct.pack(HEADER_FMT, MAGIC, VERSION, len(index),
                              DATA_SIZE, data_offset, 0))
        for lba, count, si in index:
            dst.write(struct.pack(RUN_FMT, lba, count, si))
        dst.write(b"\0" * (data_offset - index_end))

        short = 0
        for lo, hi in runs:
            src.seek(lo * RAW_SECTOR)
            for lba in range(lo, hi):
                raw = src.read(RAW_SECTOR)
                if len(raw) < RAW_SECTOR:
                    # Past the end of the image. Write zeros rather than a short
                    # file: the index already promised this sector exists, and a
                    # truncated pack would make every later run read misaligned.
                    dst.write(b"\0" * DATA_SIZE)
                    short += 1
                    continue
                dst.write(raw[DATA_OFFSET:DATA_OFFSET + DATA_SIZE])

    if short:
        print(f"WARNING   : {short} sectors past end of image "
              f"({disc_sectors} sectors) written as zeros")
    print(f"wrote     : {args.out} ({os.path.getsize(args.out) / 1048576:.1f} MB)")


if __name__ == "__main__":
    main()
