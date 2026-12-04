#!/usr/bin/env python3
"""Extract one file from a raw 128 KB VMU flash image (Flycast vmu_save_*.bin).

    vmu_extract.py <image.bin> <NAME>        -> file bytes on stdout

VMU layout: 256 blocks x 512 bytes. Block 255 is the root block, which gives
the FAT block (u16 @0x46) and the directory's last block and length
(u16 @0x4A, u16 @0x4C). The directory is read from that block downwards; each
entry is 32 bytes: type @0 (0x00 empty), first block u16 @2, name[12] @4,
size in blocks u16 @0x18. The FAT holds one u16 per block: the next block, or
0xFFFA at the end of a chain.
"""
import struct
import sys

BLOCK = 512


def main():
    img = open(sys.argv[1], "rb").read()
    want = sys.argv[2].encode()
    if len(img) < 256 * BLOCK:
        sys.exit("image too small: %d bytes" % len(img))

    def blk(n):
        return img[n * BLOCK:(n + 1) * BLOCK]

    root = blk(255)
    fat_blk, = struct.unpack_from("<H", root, 0x46)
    dir_blk, dir_len = struct.unpack_from("<HH", root, 0x4A)
    fat = struct.unpack("<256H", blk(fat_blk))

    for d in range(dir_len):
        b = blk(dir_blk - d)
        for off in range(0, BLOCK, 32):
            e = b[off:off + 32]
            if e[0] == 0:
                continue
            name = e[4:16].rstrip(b"\0 ")
            if name != want:
                continue
            first, = struct.unpack_from("<H", e, 2)
            nblk, = struct.unpack_from("<H", e, 0x18)
            out, cur = bytearray(), first
            for _ in range(nblk):
                out += blk(cur)
                cur = fat[cur]
                if cur == 0xFFFA:
                    break
            sys.stdout.buffer.write(bytes(out).rstrip(b"\0"))
            return
    sys.exit("%s not found on VMU" % want.decode())


if __name__ == "__main__":
    main()
