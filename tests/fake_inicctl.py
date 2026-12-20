#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Fake `inicctl rd/wr` backed by a JSON file ($FAKE_STATE) for host tests.

Models the memory window at 0x10180000 with the BBP_CSR_CFG (0x101c) and
RF_CSR_CFG (0x500) indirect interfaces, including a BUSY bit that stays set
for one read after each kick.
"""
import json
import os
import sys

BASE = 0x10180000
BBP_CSR, RF_CSR = 0x101c, 0x0500
BUSY, BBP_RW, BBP_RD, RF_WR = 0x20000, 0x80000, 0x10000, 0x10000


def load(path):
    if os.path.exists(path):
        with open(path) as f:
            st = json.load(f)
    else:
        st = {}
    st.setdefault("mac", {})
    st.setdefault("soc", {})
    st.setdefault("bbp", [0] * 256)
    st.setdefault("rf", [0] * 64)
    st.setdefault("pending", {})
    return st


def rd32(st, addr):
    if addr >= BASE and addr < BASE + 0x10000:
        off = addr - BASE
        val = st["mac"].get(str(off), 0)
        if off in (BBP_CSR, RF_CSR) and st["pending"].get(str(off)):
            st["pending"][str(off)] = 0
            return val | BUSY
        return val
    return st["soc"].get(str(addr), 0)


def wr32(st, addr, val):
    off = addr - BASE
    if off == BBP_CSR:
        reg = (val >> 8) & 0xff
        if val & BBP_RD:
            val = (val & ~0xff) | st["bbp"][reg]
        else:
            st["bbp"][reg] = val & 0xff
        st["pending"][str(off)] = 1
        st["mac"][str(off)] = val & ~BUSY
    elif off == RF_CSR:
        reg = (val >> 8) & 0x3f
        if val & RF_WR:
            st["rf"][reg] = val & 0xff
        else:
            val = (val & ~0xff) | st["rf"][reg]
        st["pending"][str(off)] = 1
        st["mac"][str(off)] = val & ~BUSY
    elif addr >= BASE and addr < BASE + 0x10000:
        st["mac"][str(off)] = val
    else:
        st["soc"][str(addr)] = val


def main():
    path = os.environ["FAKE_STATE"]
    st = load(path)
    cmd = sys.argv[1]
    addr = int(sys.argv[2], 0)
    if cmd == "rd":
        n = int(sys.argv[3], 0) if len(sys.argv) > 3 else 16
        data = bytearray()
        for a in range(addr, addr + n, 4):
            data += rd32(st, a).to_bytes(4, "little")
        data = data[:n]
        for i in range(0, n, 16):
            print("  %04x: %s" % (i, " ".join("%02x" % b for b in data[i:i + 16])))
    elif cmd == "wr":
        raw = bytes.fromhex(sys.argv[3])
        for i in range(0, len(raw) - 3, 4):
            wr32(st, addr + i, int.from_bytes(raw[i:i + 4], "little"))
    else:
        sys.exit(2)
    with open(path, "w") as f:
        json.dump(st, f)


if __name__ == "__main__":
    main()
