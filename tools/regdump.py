#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Dump RT3883 Wi-Fi state (MAC, BBP, RFCSR, a few SoC registers) through
inicctl into a text file that tools/regcmp.py can compare.

Format, one register per line:
    mac 0x1328 0x32050f0a
    bbp 66 0x38
    rf 6 0x40
    soc 0x1000064c 0x00000001

Run it on the router against the open firmware after `inicctl wifi-init` and
`inicctl channel N`. A dump from the vendor driver can be written in the same
format by any means (the file is plain text).

Reads with side effects are avoided: the default MAC range stops before the
statistics counters and TX_STA_FIFO (0x1700..).
"""
import argparse
import subprocess
import sys
import time

BBP_CSR_CFG = 0x101c
RF_CSR_CFG = 0x0500
BUSY = 0x00020000
BBP_RW_MODE = 0x00080000
BBP_READ = 0x00010000

SOC_REGS = [0x10000010, 0x10000014, 0x1000002c, 0x10000060,
            0x10000648, 0x1000064c]


class Ctl:
    def __init__(self, inicctl, base, verbose=False):
        self.inicctl = inicctl.split()
        self.base = base
        self.verbose = verbose

    def _run(self, *args):
        out = subprocess.run(self.inicctl + [str(a) for a in args],
                             capture_output=True, text=True, timeout=10)
        if out.returncode != 0:
            raise RuntimeError("inicctl %s failed: %s" %
                               (" ".join(map(str, args)), out.stderr.strip() or out.stdout.strip()))
        return out.stdout

    def read_bytes(self, addr, length):
        data = bytearray()
        text = self._run("rd", hex(addr), length)
        for line in text.splitlines():
            line = line.strip()
            if ":" not in line:
                continue
            head, _, rest = line.partition(":")
            try:
                int(head, 16)
            except ValueError:
                continue
            for tok in rest.split():
                data.append(int(tok, 16))
        if len(data) < length:
            raise RuntimeError("short read at 0x%x: %d of %d bytes" %
                               (addr, len(data), length))
        return bytes(data[:length])

    def rd32(self, addr):
        return int.from_bytes(self.read_bytes(addr, 4), "little")

    def wr32(self, addr, value):
        self._run("wr", hex(addr), value.to_bytes(4, "little").hex())

    # --- Wi-Fi core indirect access --------------------------------------
    def _wait_idle(self, off, tries=50):
        for _ in range(tries):
            v = self.rd32(self.base + off)
            if not v & BUSY:
                return v
            time.sleep(0.001)
        raise RuntimeError("CSR 0x%x stuck busy" % off)

    def bbp(self, word):
        self._wait_idle(BBP_CSR_CFG)
        self.wr32(self.base + BBP_CSR_CFG,
                  BBP_RW_MODE | BUSY | BBP_READ | (word << 8))
        return self._wait_idle(BBP_CSR_CFG) & 0xff

    def rf(self, word):
        self._wait_idle(RF_CSR_CFG)
        self.wr32(self.base + RF_CSR_CFG, BUSY | ((word & 0x3f) << 8))
        return self._wait_idle(RF_CSR_CFG) & 0xff


def parse_range(text):
    lo, _, hi = text.partition("-")
    return int(lo, 0), int(hi, 0)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("-o", "--out", default="-", help="output file (default stdout)")
    ap.add_argument("--inicctl", default="inicctl", help="inicctl command")
    ap.add_argument("--base", type=lambda x: int(x, 0), default=0x10180000)
    ap.add_argument("--mac-range", default="0x1000-0x1700",
                    help="MAC offsets to dump, lo-hi (default %(default)s)")
    ap.add_argument("--no-bbp", action="store_true")
    ap.add_argument("--no-rf", action="store_true")
    ap.add_argument("--no-soc", action="store_true")
    args = ap.parse_args(argv)

    ctl = Ctl(args.inicctl, args.base)
    lines = ["# inic regdump v1 base=0x%08x" % args.base]

    lo, hi = parse_range(args.mac_range)
    off = lo
    while off < hi:
        n = min(1024, hi - off)
        blk = ctl.read_bytes(args.base + off, n)
        for i in range(0, n - 3, 4):
            lines.append("mac 0x%04x 0x%08x" %
                         (off + i, int.from_bytes(blk[i:i + 4], "little")))
        off += n
    if not args.no_bbp:
        for w in range(256):
            lines.append("bbp %d 0x%02x" % (w, ctl.bbp(w)))
    if not args.no_rf:
        for w in range(64):
            lines.append("rf %d 0x%02x" % (w, ctl.rf(w)))
    if not args.no_soc:
        for a in SOC_REGS:
            lines.append("soc 0x%08x 0x%08x" % (a, ctl.rd32(a)))

    text = "\n".join(lines) + "\n"
    if args.out == "-":
        sys.stdout.write(text)
    else:
        with open(args.out, "w") as f:
            f.write(text)
        print("wrote %s (%d registers)" % (args.out, len(lines) - 1), file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
