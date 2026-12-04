#!/usr/bin/env python3
"""Build FMV.PAK: the story movies, demuxed into frames ahead of time.

On the disc a movie interleaves STR video sectors (32-byte header + 2016 bytes
of MDEC bitstream) with XA audio sectors. Here each movie becomes a run of
records in disc order, so dc_port/src/fmv_dc.c reads one file front to back:
no demux and no second file (seek) for the sound.

    python3 mkfmvpack.py "Silent Hill (USA).bin" FMV.PAK

Layout (little-endian):
    header   "SHFV", version, movie count, then per movie (FMV table index
             0..29, same order as fmv_xbox.c): u32 offset, u32 bytes,
             u32 frames (0 = movie not in the pack)
    record   u16 width, u16 height, u16 audio sectors, u16 0, u32 bitstream
             bytes; then the audio sectors (subheader file/channel/submode/
             coding + 18 x 128 sound groups, 2308 bytes each, the XA.PAK
             entry format); then the bitstream, padded to 4 bytes.
             width 0 = audio only (the tail after the last frame).
Movies start 2048-aligned. Pack files hold disc data: they are never committed.
"""
import argparse
import os
import struct

RAW = 2352
LOGICAL_OFF = 16
CHUNK = 2016
AUDIO_ENTRY = 4 + 18 * 128
MAGIC = b"SHFV"
VERSION = 1

# fmv_xbox.c s_fmvFiles: (name, base sector, sectors). 0..8 are voice banks
# (no video); 10 is the Japanese intro.
MOVIES = [
    ("05_02152", 0x099bf, 2152), ("10_04432", 0x0a227, 4432), ("15_07496", 0x0b377, 7496),
    ("20_06552", 0x0d0bf, 6552), ("25_03904", 0x0ea57, 3904), ("30_04056", 0x0f997, 4056),
    ("35_26008", 0x1096f, 26008), ("40_10384", 0x16f07, 10384), ("45_28784", 0x19797, 28784),
    ("C1_20670", 0x20807, 20670), ("C2_20670", 0x258c5, 20670), ("M1_03500", 0x2a983, 3500),
    ("M2_01190", 0x2b72f, 1190), ("M3_02570", 0x2bbd5, 2570), ("M4_02490", 0x2c5df, 2490),
    ("M5_03140", 0x2cf99, 3140), ("M6_02112", 0x2dbdd, 2112), ("M7_01536", 0x2e41d, 1536),
    ("M8_03039", 0x2ea1d, 3039), ("M9_01730", 0x2f5fc, 1730), ("MA_03590", 0x2fcbe, 3590),
    ("MB_04850", 0x30ac4, 4850), ("MC_01930", 0x31db6, 1930), ("MD_03780", 0x32540, 3780),
    ("ME_03300", 0x33404, 3300), ("Z1_16180", 0x340e8, 16180), ("Z3_02340", 0x3801c, 2340),
    ("Z4_01590", 0x38940, 1590), ("ZC_14392", 0x38f76, 14392), ("ZZ_14239", 0x3c7ae, 14239),
]
PACKED = set(range(9, 30)) - {10}


def u16(b, o):
    return b[o] | (b[o + 1] << 8)


def u32(b, o):
    return u16(b, o) | (u16(b, o + 2) << 16)


def demux(src, base, count):
    """Yields (w, h, [audio entries], bitstream) like str_demux.c."""
    audio, chunks, info, lock = [], [], None, None

    def emit():
        w, h, n, size = info
        bs = b"".join(chunks)[: size * 2]   # frame size is in halfwords
        return (w, h, audio, bs) if len(chunks) == n else None

    for i in range(count):
        src.seek((base + i) * RAW + LOGICAL_OFF)
        s = src.read(2336)
        if len(s) < 2336:
            break
        if s[2] & 0x04:
            audio.append(s[0:4] + s[8:8 + 18 * 128])
            continue
        hdr = s[8:40]
        if u16(hdr, 0) != 0x0160 or u16(hdr, 2) != 0x8001:
            continue
        sec, n, frame, size = u16(hdr, 4), u16(hdr, 6), u32(hdr, 8), u32(hdr, 12)
        if lock is not None and frame != lock:
            rec = emit()
            if rec:
                yield rec
                audio = []
            chunks, lock = [], None
        if lock is None:
            if sec != 0:
                continue                      # resync on the next frame start
            lock, info = frame, (u16(hdr, 16), u16(hdr, 18), n, size)
        if sec != len(chunks):
            chunks, lock = [], None           # out of order: drop the frame
            continue
        chunks.append(s[40:40 + CHUNK])
        if len(chunks) == n:
            yield emit()
            audio, chunks, lock = [], [], None
    if audio:
        yield (0, 0, audio, b"")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("bin")
    ap.add_argument("out")
    args = ap.parse_args()

    hdr_size = 12 + len(MOVIES) * 12
    table = [(0, 0, 0)] * len(MOVIES)
    total_frames = 0
    with open(args.bin, "rb") as src, open(args.out, "wb") as dst:
        dst.write(b"\0" * hdr_size)
        for idx, (name, base, count) in enumerate(MOVIES):
            if idx not in PACKED:
                continue
            dst.write(b"\0" * (-dst.tell() % 2048))
            start, frames, dims = dst.tell(), 0, set()
            for w, h, audio, bs in demux(src, base, count):
                dst.write(struct.pack("<HHHHI", w, h, len(audio), 0, len(bs)))
                for a in audio:
                    dst.write(a)
                dst.write(bs + b"\0" * (-len(bs) % 4))
                if w:
                    frames += 1
                    dims.add((w, h))
            table[idx] = (start, dst.tell() - start, frames)
            total_frames += frames
            print(f"{name}: {frames} frames {sorted(dims)} {(dst.tell() - start) / 1048576:.1f} MB")
        dst.seek(0)
        dst.write(struct.pack("<4sII", MAGIC, VERSION, len(MOVIES)))
        for t in table:
            dst.write(struct.pack("<III", *t))
    print(f"wrote {args.out}: {total_frames} frames, {os.path.getsize(args.out) / 1048576:.1f} MB")


if __name__ == "__main__":
    main()
