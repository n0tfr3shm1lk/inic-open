#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Generate the RT5392 MAC register init table from mainline rt2800lib.c.

    gen_rt2800_mac_table.py <rt2x00 dir> > firmware/src/rt5392_mac_table.h

The generator "executes" the straight-line part of rt2800_init_registers()
for an RT5392 PCIe device: it resolves the chip/bus conditionals, follows
register read / set_field32 / register write sequences and emits one entry per
write: {offset, mask, value}. A full write has mask 0xffffffff; a
read-modify-write keeps the bits outside `mask`. Loops, filters and helper
calls are not table material and are listed in the header as TODO items that
the firmware implements by hand.
"""
import re
import sys

CHIP = "RT5392"
FLAGS = {"is_pcie": True, "is_usb": False, "is_soc": False, "is_pci": True}
CONSTS = {"AGGREGATION_SIZE": 3840, "IEEE80211_MAX_RTS_THRESHOLD": 2353}


def load_defs(h):
    regs, fields = {}, {}
    for m in re.finditer(r"^#define\s+([A-Z0-9_]+)\s+(0x[0-9a-fA-F]+)\s*$", h, re.M):
        regs.setdefault(m.group(1), int(m.group(2), 16))
    for m in re.finditer(r"^#define\s+([A-Z0-9_]+)\s+FIELD32\((0x[0-9a-fA-F]+)\)", h, re.M):
        fields[m.group(1)] = int(m.group(2), 16)
    return regs, fields


def cond_true(c):
    c = re.sub(r"\s+", " ", c.strip())
    c = re.sub(r"rt2x00_rt_rev_(?:lt|gte|lte|gt)\([^)]*\)", "False", c)
    c = re.sub(r"rt2x00_rt_rev\([^)]*\)", "False", c)
    c = re.sub(r"rt2x00_rt\(rt2x00dev,\s*(\w+)\)",
               lambda m: "True" if m.group(1) == CHIP else "False", c)
    c = re.sub(r"rt2x00_is_(\w+)\(rt2x00dev\)",
               lambda m: str(FLAGS.get("is_" + m.group(1), False)), c)
    c = re.sub(r"rt2800_is_305x_soc\(rt2x00dev\)", "False", c)
    c = re.sub(r"!\s*test_bit\([^)]*\)", "True", c)
    c = c.replace("&&", " and ").replace("||", " or ")
    c = re.sub(r"!(?!=)", " not ", c)
    return bool(eval(c, {"True": True, "False": False}))  # noqa: S307


def extract(src, start_pat, end_pat):
    a = src.index(start_pat)
    b = src.index(end_pat, a)
    return src[a:b]


def tokens(body):
    """Split a C function body into statements and brace structure."""
    out, i, n = [], 0, len(body)
    buf = ""
    while i < n:
        ch = body[i]
        if body.startswith("/*", i):
            i = body.index("*/", i) + 2
            continue
        if body.startswith("//", i):
            i = body.index("\n", i)
            continue
        if ch in "{};":
            if buf.strip():
                out.append(("stmt" if ch == ";" else "head", buf.strip()))
            out.append((ch, ch))
            buf = ""
        else:
            buf += ch
        i += 1
    return out


def run(toks, regs, fields, emit, state):
    i = 0
    while i < len(toks):
        kind, text = toks[i]
        if kind == "head":
            # if / else if / else / for / while chain
            m = re.match(r"(?:else\s+)?if\s*\((.*)\)\s*$", text, re.S)
            j, depth = i + 1, 0  # toks[j] is '{'
            assert toks[j][0] == "{", text
            k = j
            while True:
                if toks[k][0] == "{":
                    depth += 1
                elif toks[k][0] == "}":
                    depth -= 1
                    if depth == 0:
                        break
                k += 1
            block = toks[j + 1:k]
            if text.startswith("for") or text.startswith("while"):
                state.setdefault("skipped", []).append(text[:60])
                i = k + 1
                continue
            # collect the whole if/else-if/else chain
            chain = [(m.group(1) if m else None, block, text.startswith("else") and not m)]
            if text.startswith("if") or text.startswith("else if") or text.startswith("else"):
                pass
            i = k + 1
            taken = False
            first = True
            cur_cond, cur_block = (m.group(1) if m else None), block
            while True:
                if not taken and (cur_cond is None or cond_true(cur_cond)):
                    run(cur_block, regs, fields, emit, state)
                    taken = True
                if i < len(toks) and toks[i][0] == "head" and toks[i][1].startswith("else"):
                    mm = re.match(r"else\s+if\s*\((.*)\)\s*$", toks[i][1], re.S)
                    cur_cond = mm.group(1) if mm else None
                    j = i + 1
                    depth, k = 0, j
                    while True:
                        if toks[k][0] == "{":
                            depth += 1
                        elif toks[k][0] == "}":
                            depth -= 1
                            if depth == 0:
                                break
                        k += 1
                    cur_block = toks[j + 1:k]
                    i = k + 1
                    continue
                break
            continue
        if kind == "stmt":
            stmt(text, regs, fields, emit, state)
        i += 1


def num(expr, state):
    expr = expr.strip()
    expr = expr.replace("drv_data->max_psdu", str(state.get("max_psdu", 0)))
    for k, v in CONSTS.items():
        expr = re.sub(r"\b%s\b" % k, str(v), expr)
    return eval(expr, {})  # noqa: S307


def stmt(text, regs, fields, emit, state):
    text = re.sub(r"\s+", " ", text)
    m = re.match(r"reg = rt2800_register_read\(rt2x00dev, (\w+)\)$", text)
    if m:
        state["cur"] = m.group(1)
        state["mask"], state["val"] = 0, 0
        state["is_read_only"] = True
        return
    m = re.match(r"rt2x00_set_field32\(&reg, (\w+), (.+)\)$", text)
    if m:
        fm = fields[m.group(1)]
        v = num(m.group(2), state)
        sh = (fm & -fm).bit_length() - 1
        state["mask"] |= fm
        state["val"] = (state["val"] & ~fm) | ((v << sh) & fm)
        state["is_read_only"] = False
        return
    m = re.match(r"rt2800_register_write\(rt2x00dev, (\w+), reg\)$", text)
    if m and m.group(1) == state.get("cur"):
        emit(regs[m.group(1)], m.group(1), state["mask"] or 0xffffffff, state["val"],
             rmw=True)
        return
    m = re.match(r"rt2800_register_write\(rt2x00dev, (\w+), (0x[0-9a-fA-F]+|\d+)\)$", text)
    if m:
        emit(regs[m.group(1)], m.group(1), 0xffffffff, int(m.group(2), 0))
        return
    m = re.match(r"reg = rt2x00_rt\(rt2x00dev, (\w+)\) \? (0x\w+) : (0x\w+)$", text)
    if m:
        state["tern"] = int(m.group(2) if m.group(1) == CHIP else m.group(3), 16)
        return
    m = re.match(r"rt2800_register_write\(rt2x00dev, (\w+), reg\)$", text)
    if m and "tern" in state:
        emit(regs[m.group(1)], m.group(1), 0xffffffff, state.pop("tern"))
        return
    if text == "rt2800_config_filter(rt2x00dev, FIF_ALLMULTI)":
        # Values from rt2800_config_filter() with only FIF_ALLMULTI set and
        # CONFIG_MONITORING clear.
        flt = [("CRC_ERROR", 1), ("PHY_ERROR", 1), ("NOT_TO_ME", 1),
               ("NOT_MY_BSSD", 0), ("VER_ERROR", 1), ("MULTICAST", 0),
               ("BROADCAST", 0), ("DUPLICATE", 1), ("CF_END_ACK", 1),
               ("CF_END", 1), ("ACK", 1), ("CTS", 1), ("RTS", 1),
               ("PSPOLL", 1), ("BA", 0), ("BAR", 1), ("CNTL", 1)]
        mask = val = 0
        for name, v in flt:
            fm = fields["RX_FILTER_CFG_DROP_" + name]
            sh = (fm & -fm).bit_length() - 1
            mask |= fm
            val |= (v << sh) & fm
        emit(regs["RX_FILTER_CFG"], "RX_FILTER_CFG", mask, val, rmw=True)
        return
    m = re.match(r"drv_data->max_psdu = (\d+)$", text)
    if m:
        state["max_psdu"] = int(m.group(1))
        return
    m = re.match(r"reg = rt2800_register_read\(rt2x00dev, (\w+)\)", text)
    state.setdefault("other", []).append(text[:90])


def main():
    d = sys.argv[1]
    h = open(d + "/rt2800.h").read()
    src = open(d + "/rt2800lib.c").read()
    regs, fields = load_defs(h)
    body = extract(src, "rt2800_register_write(rt2x00dev, LEGACY_BASIC_RATE, 0x0000013f);",
                   "\treturn 0;\n}")
    # the MAX_LEN_CFG block needs the usb/pci branch results before set_field
    entries = []

    def emit(off, name, mask, val, rmw=False):
        entries.append((off, name, mask, val))

    state = {}
    toks = tokens("{" + body + "}")[1:-1]
    run(toks, regs, fields, emit, state)

    print("/* SPDX-License-Identifier: GPL-2.0 */")
    print("/*")
    print(" * Generated by tools/gen_rt2800_mac_table.py from mainline rt2800lib.c")
    print(" * (rt2800_init_registers, %s, PCIe). Do not edit by hand." % CHIP)
    print(" * Each entry: register = (register & ~mask) | value; mask 0xffffffff is a plain write.")
    print(" * Not in the table, done by code: loops over")
    print(" * shared keys / WCID / IV-EIV / beacons, and clearing the RX/TX statistics counters.")
    print(" */")
    print("#ifndef INIC_FW_RT5392_MAC_TABLE_H")
    print("#define INIC_FW_RT5392_MAC_TABLE_H")
    print("")
    print("struct rt5392_mac_entry { unsigned short off; unsigned int mask; unsigned int val; };")
    print("")
    print("static const struct rt5392_mac_entry rt5392_mac_table[] = {")
    for off, name, mask, val in entries:
        print("\t{ 0x%04x, 0x%08xu, 0x%08xu }, /* %s */" % (off, mask, val, name))
    print("};")
    print("")
    print("#endif")
    for s in state.get("skipped", []):
        sys.stderr.write("skipped loop: %s\n" % s)
    for s in state.get("other", []):
        sys.stderr.write("unhandled: %s\n" % s)


if __name__ == "__main__":
    main()
