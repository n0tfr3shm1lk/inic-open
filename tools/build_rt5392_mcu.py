#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Assemble the minimal RT5392 MCU firmware into an 8 KiB rt2860.bin image.

The assembler covers the small 8051 instruction subset used by
firmware/mcu/rt5392_mcu.asm. The output has the same format that the host
driver and rt2800 check_firmware() expect: 8192 bytes, with the CRC-16/CCITT
(reflected 0x8408, init 0xffff) of the first 8190 bytes stored little-endian
in the last two bytes.
"""
import argparse
import hashlib
import re
import sys

FW_SIZE = 8192
CRC_SIZE = 2


def crc_ccitt(data):
    crc = 0xffff
    for byte in data:
        crc ^= byte
        for _ in range(8):
            crc = ((crc >> 1) ^ 0x8408) if (crc & 1) else (crc >> 1)
            crc &= 0xffff
    return crc


class AsmError(Exception):
    pass


BITS = {
    "acc.0": 0xE0, "acc.1": 0xE1, "acc.2": 0xE2, "acc.3": 0xE3,
    "acc.4": 0xE4, "acc.5": 0xE5, "acc.6": 0xE6, "acc.7": 0xE7,
}

SFRS = {
    "sp": 0x81, "dpl": 0x82, "dph": 0x83, "psw": 0xD0,
}


def number(token, labels=None):
    token = token.strip()
    if labels is not None and token.lower() in labels:
        return labels[token.lower()]
    try:
        return int(token, 0)
    except ValueError as exc:
        raise AsmError("bad value: %s" % token) from exc


def parse_source(text):
    lines = []
    for lineno, raw in enumerate(text.splitlines(), 1):
        line = raw.split(";", 1)[0].strip()
        if not line:
            continue
        lines.append((lineno, line))
    return lines


def split_operands(text):
    if not text:
        return []
    return [p.strip() for p in text.split(",")]


def instr_size(mnemonic, ops):
    m = mnemonic.lower()
    if m in ("ljmp",):
        return 3
    if m in ("sjmp", "jz", "jnz", "jc", "jnc"):
        return 2
    if m in ("jb", "jnb"):
        return 3
    if m == "cjne":
        if ops[1].lower() == "a":
            return 3
        return 3
    if m == "mov":
        dst = ops[0].lower()
        src = ops[1].lower()
        if src.startswith("#"):
            return 3 if (dst == "dptr" or dst in SFRS) else 2
        if dst == "dptr":
            return 3
        if dst == "a":
            return 1 if (re.fullmatch(r"r[0-7]", src) or
                         src in ("@r0", "@r1")) else 2
        if dst.startswith("@") or re.fullmatch(r"r[0-7]", dst):
            return 1 if src == "a" else 2
        return 2
    if m == "movx":
        return 1
    if m in ("clr", "setb", "nop", "inc"):
        if m == "clr" and len(ops) == 1 and ops[0].lower() == "a":
            return 1
        if m == "setb" and len(ops) == 1 and ops[0].lower() == "c":
            return 1
        if m == "clr" and len(ops) == 1 and ops[0].lower() == "c":
            return 1
        if m == "clr" or m == "setb":
            return 2
        if m == "inc" and len(ops) == 1:
            return 1 if ops[0].lower().startswith("r") or ops[0].lower() == "dptr" else 2
        return 1
    if m == "add":
        if ops[1].startswith("#"):
            return 2
        if ops[1].lower().startswith("r"):
            return 1
        if ops[1].startswith("@"):
            return 1
        return 2
    if m == "anl":
        if ops[0].lower() == "a":
            return 2 if ops[1].startswith("#") else 1
        return 2
    raise AsmError("unsupported mnemonic: %s" % mnemonic)


def encode(mnemonic, ops, pc, labels, lineno):
    m = mnemonic.lower()

    def rel(target):
        tgt = number(target, labels)
        offset = tgt - (pc + 3)
        if m in ("sjmp", "jz", "jnz", "jc", "jnc"):
            offset = tgt - (pc + 2)
        if offset < -128 or offset > 127:
            raise AsmError("line %d: branch out of range: %s" % (lineno, target))
        return offset & 0xff

    def bit(token):
        t = token.strip().lower()
        if t in BITS:
            return BITS[t]
        return number(t, labels) & 0xff

    if m == "ljmp":
        tgt = number(ops[0], labels)
        return [0x02, (tgt >> 8) & 0xff, tgt & 0xff]
    if m == "sjmp":
        return [0x80, rel(ops[0])]
    if m == "jz":
        return [0x60, rel(ops[0])]
    if m == "jnz":
        return [0x70, rel(ops[0])]
    if m in ("jb", "jnb"):
        return [0x20 if m == "jb" else 0x30, bit(ops[0]), rel(ops[1])]
    if m == "cjne":
        if ops[0].lower() != "a" or not ops[1].startswith("#"):
            raise AsmError("line %d: only CJNE A,#imm,label is supported" % lineno)
        return [0xB4, number(ops[1][1:], labels) & 0xff, rel(ops[2])]
    if m == "movx":
        dst, src = ops[0].lower(), ops[1].lower()
        if dst == "a" and src == "@dptr":
            return [0xE0]
        if dst == "@dptr" and src == "a":
            return [0xF0]
        raise AsmError("line %d: unsupported MOVX form" % lineno)
    if m == "clr":
        t = ops[0].lower()
        if t == "a":
            return [0xE4]
        if t == "c":
            return [0xC3]
        return [0xC2, bit(ops[0])]
    if m == "setb":
        t = ops[0].lower()
        if t == "c":
            return [0xD3]
        return [0xD2, bit(ops[0])]
    if m == "nop":
        return [0x00]
    if m == "inc":
        t = ops[0].lower()
        if t == "dptr":
            return [0xA3]
        if t == "a":
            return [0x04]
        if re.fullmatch(r"r[0-7]", t):
            return [0x08 + int(t[1])]
        return [0x05, number(ops[0], labels) & 0xff]
    if m == "mov":
        dst, src = ops[0], ops[1]
        d = dst.lower()
        s = src.lower()
        if s.startswith("#"):
            val = number(src[1:], labels)
            if d == "dptr":
                return [0x90, (val >> 8) & 0xff, val & 0xff]
            if d == "a":
                return [0x74, val & 0xff]
            if re.fullmatch(r"r[0-7]", d):
                return [0x78 + int(d[1]), val & 0xff]
            if d in SFRS:
                return [0x75, SFRS[d], val & 0xff]
            return [0x75, number(dst, labels) & 0xff, val & 0xff]
        if d == "a":
            if re.fullmatch(r"r[0-7]", s):
                return [0xE8 + int(s[1])]
            if s == "@r0":
                return [0xE6]
            if s == "@r1":
                return [0xE7]
            return [0xE5, number(src, labels) & 0xff]
        if d == "dptr":
            raise AsmError("line %d: MOV DPTR needs #imm16" % lineno)
        if d in SFRS:
            if s == "a":
                return [0xF5, SFRS[d]]
            if re.fullmatch(r"r[0-7]", s):
                return [0x88 + int(s[1]), SFRS[d]]
            raise AsmError("line %d: unsupported MOV to SFR" % lineno)
        if re.fullmatch(r"r[0-7]", d):
            if s == "a":
                return [0xF8 + int(d[1])]
            return [0xA8 + int(d[1]), number(src, labels) & 0xff]
        if d == "@r0" or d == "@r1":
            if s == "a":
                return [0xF6 if d == "@r0" else 0xF7]
            return [0xA6 if d == "@r0" else 0xA7, number(src, labels) & 0xff]
        if s == "a":
            return [0xF5, number(dst, labels) & 0xff]
        raise AsmError("line %d: unsupported MOV form: %s" % (lineno, " ".join(ops)))
    if m == "add":
        src = ops[1].lower()
        if src.startswith("#"):
            return [0x24, number(src[1:], labels) & 0xff]
        if re.fullmatch(r"r[0-7]", src):
            return [0x28 + int(src[1])]
        if src == "@r0":
            return [0x26]
        if src == "@r1":
            return [0x27]
        return [0x25, number(ops[1], labels) & 0xff]
    if m == "anl":
        src = ops[1].lower()
        if ops[0].lower() != "a":
            raise AsmError("line %d: unsupported ANL form" % lineno)
        if src.startswith("#"):
            return [0x54, number(src[1:], labels) & 0xff]
        if re.fullmatch(r"r[0-7]", src):
            return [0x58 + int(src[1])]
        return [0x55, number(ops[1], labels) & 0xff]
    raise AsmError("line %d: unsupported instruction: %s" % (lineno, mnemonic))


def assemble(text):
    lines = parse_source(text)
    # Pass 1: addresses and labels.
    labels = {}
    items = []
    pc = 0
    for lineno, line in lines:
        if line.startswith("."):
            parts = line.split()
            directive = parts[0].lower()
            if directive == ".org":
                pc = number(parts[1])
            elif directive in (".module", ".area"):
                pass
            else:
                raise AsmError("line %d: unsupported directive: %s" % (lineno, parts[0]))
            continue
        if ":" in line:
            label, rest = line.split(":", 1)
            label = label.strip().lower()
            if not re.fullmatch(r"[a-z_][a-z0-9_]*", label):
                raise AsmError("line %d: bad label: %s" % (lineno, label))
            if label in labels:
                raise AsmError("line %d: duplicate label: %s" % (lineno, label))
            labels[label] = pc
            line = rest.strip()
            if not line:
                continue
        fields = line.split(None, 1)
        mnemonic = fields[0]
        ops = split_operands(fields[1] if len(fields) > 1 else "")
        size = instr_size(mnemonic, ops)
        items.append((lineno, pc, mnemonic, ops))
        pc += size
    if pc > FW_SIZE:
        raise AsmError("firmware code exceeds %d bytes" % FW_SIZE)

    # Pass 2: encode.
    image = bytearray([0xff]) * FW_SIZE
    for lineno, addr, mnemonic, ops in items:
        try:
            code = encode(mnemonic, ops, addr, labels, lineno)
        except AsmError:
            raise
        image[addr:addr + len(code)] = bytes(code)
    return image, labels


def build(text):
    image, labels = assemble(text)
    crc = crc_ccitt(image[:FW_SIZE - CRC_SIZE])
    image[FW_SIZE - 2] = crc & 0xff
    image[FW_SIZE - 1] = (crc >> 8) & 0xff
    return bytes(image), labels


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", nargs="?", default="firmware/mcu/rt5392_mcu.asm")
    parser.add_argument("output", nargs="?", default="-")
    args = parser.parse_args(argv)
    try:
        with open(args.source, "r", encoding="utf-8") as f:
            image, labels = build(f.read())
    except (OSError, AsmError) as exc:
        print("build_rt5392_mcu: %s" % exc, file=sys.stderr)
        return 1
    if args.output == "-":
        sys.stdout.buffer.write(image)
    else:
        with open(args.output, "wb") as f:
            f.write(image)
        code_end = max(i for i, b in enumerate(image[:-CRC_SIZE]) if b != 0xff) + 1
        print("%s: %d bytes, code_end=0x%04x, crc=0x%04x, md5=%s" %
              (args.output, len(image), code_end,
               image[FW_SIZE - 2] | (image[FW_SIZE - 1] << 8),
               hashlib.md5(image).hexdigest()))
    return 0


if __name__ == "__main__":
    sys.exit(main())
