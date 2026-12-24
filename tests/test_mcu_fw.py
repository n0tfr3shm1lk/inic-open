#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Host test for tools/build_rt5392_mcu.py and the open MCU firmware image."""
import os
import sys
import tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, os.path.join(ROOT, "tools"))

import build_rt5392_mcu as mcu  # noqa: E402


def check(cond, msg):
    if not cond:
        print("FAIL: " + msg, file=sys.stderr)
        sys.exit(1)


def main():
    src = os.path.join(ROOT, "firmware", "mcu", "rt5392_mcu.asm")
    with open(src, "r", encoding="utf-8") as f:
        image, labels = mcu.build(f.read())

    check(len(image) == 8192, "image size")
    # CRC check value from tests/test_wifi53.c (CRC-16/MCRF4XX).
    check(mcu.crc_ccitt(b"123456789") == 0x6f91, "CRC reference")
    check(mcu.crc_ccitt(image[:8190]) ==
          (image[8190] | (image[8191] << 8)), "stored CRC")
    # Reset vector jumps to start.
    start = labels["start"]
    check(image[0:3] == bytes([0x02, (start >> 8) & 0xff, start & 0xff]),
          "reset vector")
    check(start == 0x40, "start address")
    # PBF ready write: MOV DPTR,#0x0400; MOV A,#0x80; MOVX @DPTR,A.
    pbf = bytes([0x90, 0x04, 0x00, 0x74, 0x80, 0xF0])
    check(pbf in image[:0x100], "PBF ready write")
    # BBP agent proxy must copy all three bytes back to H2M_BBP_AGENT;
    # otherwise the busy bit in 0x702a stays set and the host times out.
    proxy = bytes([0x90, 0x70, 0x2A, 0xE0, 0x30, 0xE1])
    check(proxy in image[:0x200], "BBP agent busy test")
    check(bytes([0x90, 0x10, 0x1E, 0xE0]) in image, "BBP busy wait")
    # No interrupts are enabled: interrupt vectors are left 0xff.
    check(all(b == 0xff for b in image[3:0x40]), "vectors unused")

    # Bad input is rejected.
    try:
        mcu.build(".org 0\nmov a,#1\nbadop\n")
    except mcu.AsmError:
        pass
    else:
        check(False, "bad mnemonic accepted")

    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "rt5392_mcu.bin")
        check(mcu.main([src, out]) == 0, "CLI build")
        with open(out, "rb") as f:
            check(f.read() == image, "CLI output")

    print("test_mcu_fw: ok")


if __name__ == "__main__":
    main()
