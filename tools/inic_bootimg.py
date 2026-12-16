#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Create a Boot ROM firmware file for the iNIC from a raw binary."""

import struct
import sys
import zlib

MAGIC = 0x18140801


def main() -> int:
    if len(sys.argv) < 3:
        print(f"usage: {sys.argv[0]} firmware.raw firmware.bootrom.bin")
        return 2
    src = open(sys.argv[1], "rb").read()
    hdr = struct.pack("<II12s16sI", MAGIC, zlib.crc32(src) & 0xFFFFFFFF,
                      b'"open-inic"', b"20261216", len(src))
    with open(sys.argv[2], "wb") as f:
        f.write(src)
        f.write(hdr)
    print(f"wrote {sys.argv[2]}: body {len(src)} bytes, crc={zlib.crc32(src):#08x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
