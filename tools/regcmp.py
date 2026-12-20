#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Compare two register dumps (see tools/regdump.py) and list differences.

    regcmp.py vendor.txt ours.txt

Volatile registers (timers, statistics) are ignored by default. Names come
from `#define REG_*` constants in firmware/src when available. Exit status is
1 when differences remain, so the tool can be used in scripts.
"""
import argparse
import os
import re
import sys

# TSF timer (0x111c/0x1120), TBTT timer (0x1124), channel idle/busy counters
# (0x1130..0x1138) and MAC_STATUS_CFG change on their own.
DEFAULT_IGNORE = {0x111c, 0x1120, 0x1124, 0x1130, 0x1134, 0x1138, 0x1200}

BUILTIN_NAMES = {
    0x1004: "MAC_SYS_CTRL", 0x1008: "MAC_ADDR_DW0", 0x100c: "MAC_ADDR_DW1",
    0x1010: "MAC_BSSID_DW0", 0x1014: "MAC_BSSID_DW1", 0x101c: "BBP_CSR_CFG",
    0x1100: "XIFS_TIME_CFG", 0x1104: "BKOFF_SLOT_CFG",
    0x1114: "BCN_TIME_CFG", 0x1204: "PWR_PIN_CFG", 0x1328: "TX_PIN_CFG",
    0x132c: "TX_BAND_CFG", 0x1330: "TX_SW_CFG0", 0x1334: "TX_SW_CFG1",
    0x1338: "TX_SW_CFG2", 0x1314: "TX_PWR_CFG_0", 0x1318: "TX_PWR_CFG_1",
    0x131c: "TX_PWR_CFG_2", 0x1320: "TX_PWR_CFG_3", 0x1324: "TX_PWR_CFG_4",
    0x1400: "RX_FILTER_CFG", 0x1404: "AUTO_RSP_CFG",
}


def load_names(src_dirs):
    names = dict(BUILTIN_NAMES)
    pat = re.compile(r"#define\s+(REG_[A-Z0-9_]+)\s+(0x[0-9a-fA-F]+)u?\b")
    for d in src_dirs:
        if not os.path.isdir(d):
            continue
        for fn in os.listdir(d):
            if fn.endswith((".c", ".h")):
                with open(os.path.join(d, fn), errors="replace") as f:
                    for m in pat.finditer(f.read()):
                        val = int(m.group(2), 16)
                        if val < 0x2000:
                            names.setdefault(val, m.group(1)[4:])
    return names


def load(path):
    regs = {}
    with open(path) as f:
        for n, line in enumerate(f, 1):
            line = line.split("#", 1)[0].strip()
            if not line:
                continue
            parts = line.split()
            if len(parts) != 3 or parts[0] not in ("mac", "bbp", "rf", "soc"):
                raise ValueError("%s:%d: bad line: %r" % (path, n, line))
            kind, key, val = parts[0], int(parts[1], 0), int(parts[2], 0)
            regs[(kind, key)] = val
    return regs


def fmt_key(kind, key, names):
    if kind == "mac":
        nm = names.get(key)
        return "mac 0x%04x%s" % (key, " (%s)" % nm if nm else "")
    if kind == "soc":
        return "soc 0x%08x" % key
    return "%s %d" % (kind, key)


def fmt_val(kind, val):
    return "0x%08x" % val if kind in ("mac", "soc") else "0x%02x" % val


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("a", help="reference dump (e.g. vendor)")
    ap.add_argument("b", help="dump to check (e.g. open firmware)")
    ap.add_argument("--ignore", default="",
                    help="extra MAC offsets to ignore, comma separated")
    ap.add_argument("--no-default-ignore", action="store_true")
    ap.add_argument("--src", action="append", default=None,
                    help="directory with REG_* defines (default firmware/src)")
    ap.add_argument("--only", choices=["mac", "bbp", "rf", "soc"], action="append")
    args = ap.parse_args(argv)

    names = load_names(args.src or ["firmware/src"])
    ignore = set() if args.no_default_ignore else set(DEFAULT_IGNORE)
    for tok in filter(None, args.ignore.split(",")):
        ignore.add(int(tok, 0))

    ra, rb = load(args.a), load(args.b)
    keys = sorted(set(ra) | set(rb), key=lambda k: ({"soc": 0, "mac": 1, "bbp": 2, "rf": 3}[k[0]], k[1]))
    ndiff = 0
    for kind, key in keys:
        if args.only and kind not in args.only:
            continue
        if kind == "mac" and key in ignore:
            continue
        va, vb = ra.get((kind, key)), rb.get((kind, key))
        if va == vb:
            continue
        ndiff += 1
        sa = fmt_val(kind, va) if va is not None else "-"
        sb = fmt_val(kind, vb) if vb is not None else "-"
        extra = ""
        if va is not None and vb is not None and kind in ("mac", "soc"):
            extra = "  xor=0x%08x" % (va ^ vb)
        print("%-28s %s -> %s%s" % (fmt_key(kind, key, names), sa, sb, extra))
    print("%d difference(s) in %d compared registers" % (ndiff, len(keys)))
    return 1 if ndiff else 0


if __name__ == "__main__":
    sys.exit(main())
