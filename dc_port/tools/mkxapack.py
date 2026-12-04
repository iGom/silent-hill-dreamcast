#!/usr/bin/env python3
"""Build XA.PAK: the disc's CD-XA audio, demultiplexed per channel.

On the disc each XA container interleaves up to 16+ voice/music channels and
the PSX drive reads them all, keeping one. Here every (container, file,
channel) becomes one stream whose sectors are stored back to back, so the
Dreamcast reads only the channel it plays. dc_port/src/xa_dc.c reads it from
/cd/XA.PAK.

    python3 mkxapack.py "Silent Hill (USA).bin" XA.PAK [--max-lba 0x20807]

Layout (little-endian):
    header   "SHXA", version, xaStartLba, xaSectors, streams,
             streamTableOff, lookupOff, dataOff
    streams  per stream: firstLba, count, listOff, dataOff, file, channel, 2 pad
    lookup   per disc sector from xaStartLba: u16 stream id (0xFFFF = none)
    lists    per stream: u32 disc LBA of each of its sectors, ascending
    data     per stream, per sector: subheader file/channel/submode/coding (4)
             + the 18 x 128-byte sound groups (2304)
Pack files hold disc data: they are never committed.
"""
import argparse
import bisect
import os
import re
import struct
import sys

RAW_SECTOR = 2352
SUBHEADER = 16
PAYLOAD = 24             # 16 + 8-byte subheader
GROUPS_BYTES = 18 * 128
ENTRY = 4 + GROUPS_BYTES
MAGIC = b"SHXA"
VERSION = 1
HEADER_FMT = "<4sIIIIIII"
STREAM_FMT = "<IIIIBBBB"


def xa_containers(filetable):
    text = open(filetable, encoding="utf-8", errors="replace").read()
    rows = re.findall(r"\{\s*(0x[0-9a-fA-F]+)\s*,\s*(\d+)\s*,.*?//\s*(\S+)", text)
    starts = sorted({int(a, 16) for a, _, p in rows if p.startswith("XA/")})
    if not starts:
        sys.exit("no XA entries in the file table")
    return starts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bin")
    ap.add_argument("out")
    ap.add_argument("--filetable", default=None)
    # XaPlayer only plays the voice banks (XA files 1-9, g_FileXaLoc); the
    # movies from XA/C1_20670 on carry their own sound in FMV.PAK.
    ap.add_argument("--max-lba", type=lambda v: int(v, 0), default=0x20807)
    args = ap.parse_args()

    ft = args.filetable or os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                        "..", "..", "src", "main", "filetable.c.USA.inc")
    starts = xa_containers(os.path.normpath(ft))
    first = starts[0]
    disc = os.path.getsize(args.bin) // RAW_SECTOR
    count = min(disc, args.max_lba) - first

    keys = {}          # (container, file, channel) -> stream id
    lbas = []          # per stream: list of LBAs
    lookup = [0xFFFF] * count
    with open(args.bin, "rb") as src:
        src.seek(first * RAW_SECTOR)
        for i in range(count):
            raw = src.read(RAW_SECTOR)
            if len(raw) < RAW_SECTOR:
                break
            f, ch, sm, coding = raw[SUBHEADER:SUBHEADER + 4]
            if raw[15] != 2 or not (sm & 0x04) or not (sm & 0x20):
                continue                                  # not a Mode-2 Form-2 audio sector
            lba = first + i
            key = (bisect.bisect_right(starts, lba) - 1, f, ch)
            sid = keys.get(key)
            if sid is None:
                sid = keys[key] = len(lbas)
                lbas.append([])
            lbas[sid].append(lba)
            lookup[i] = sid
    if len(lbas) >= 0xFFFF:
        sys.exit("too many streams")

    header_size = struct.calcsize(HEADER_FMT)
    stream_size = struct.calcsize(STREAM_FMT)
    table_off = header_size
    lookup_off = table_off + len(lbas) * stream_size
    list_off = lookup_off + count * 2
    lists = []
    off = list_off
    for l in lbas:
        lists.append(off)
        off += len(l) * 4
    data_off = (off + 2047) // 2048 * 2048
    datas = []
    off = data_off
    for l in lbas:
        datas.append(off)
        off += len(l) * ENTRY
    key_of = {sid: k for k, sid in keys.items()}

    with open(args.bin, "rb") as src, open(args.out, "wb") as dst:
        dst.write(struct.pack(HEADER_FMT, MAGIC, VERSION, first, count, len(lbas),
                              table_off, lookup_off, data_off))
        for sid, l in enumerate(lbas):
            _, f, ch = key_of[sid]
            dst.write(struct.pack(STREAM_FMT, l[0], len(l), lists[sid], datas[sid], f, ch, 0, 0))
        dst.write(struct.pack("<%dH" % count, *lookup))
        for l in lbas:
            dst.write(struct.pack("<%dI" % len(l), *l))
        dst.write(b"\0" * (data_off - dst.tell()))
        for l in lbas:
            for lba in l:
                src.seek(lba * RAW_SECTOR)
                raw = src.read(RAW_SECTOR)
                dst.write(raw[SUBHEADER:SUBHEADER + 4])
                dst.write(raw[PAYLOAD:PAYLOAD + GROUPS_BYTES])
    total = sum(len(l) for l in lbas)
    print(f"xa range  : LBA {first}..{disc} ({count} sectors)")
    print(f"streams   : {len(lbas)}  audio sectors: {total}")
    print(f"wrote     : {args.out} ({os.path.getsize(args.out) / 1048576:.1f} MB)")


if __name__ == "__main__":
    main()
