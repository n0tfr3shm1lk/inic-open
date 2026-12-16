#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0
"""Pack, unpack and inspect open iNIC firmware images (INICIMG1)."""

import argparse
import struct
import sys
import zlib

MAGIC = b"INICIMG1"
VERSION = 1
HDR_FMT = "<8s7I"
HDR_FULL_FMT = "<8s8I"
HDR_SIZE = 40
COMP_RAW = 0
COMP_LZSS = 1


def crc32(data: bytes) -> int:
    return zlib.crc32(data) & 0xFFFFFFFF


def lzss_compress(data: bytes, window: int = 4096, max_len: int = 18) -> bytes:
    out = bytearray()
    positions = {}
    n = len(data)
    i = 0

    def remember(pos: int) -> None:
        if pos + 2 >= n:
            return
        key = data[pos:pos + 3]
        lst = positions.get(key)
        if lst is None:
            lst = []
            positions[key] = lst
        lst.append(pos)
        if len(lst) > 64:
            del lst[:len(lst) - 64]

    while i < n:
        flag_pos = len(out)
        out.append(0)
        flags = 0
        for bit in range(8):
            if i >= n:
                break
            best_len = 0
            best_pos = 0
            if i + 3 <= n:
                key = data[i:i + 3]
                for pos in reversed(positions.get(key, ())):
                    if i - pos > window:
                        break
                    length = 0
                    limit = min(max_len, n - i)
                    while length < limit and data[pos + length] == data[i + length]:
                        length += 1
                    if length > best_len:
                        best_len = length
                        best_pos = pos
                        if length == max_len:
                            break
            if best_len >= 3:
                flags |= 1 << bit
                enc = (i - best_pos) - 1
                out.append(enc & 0xFF)
                out.append(((best_len - 3) << 4) | ((enc >> 8) & 0x0F))
                for k in range(best_len):
                    remember(i + k)
                i += best_len
            else:
                out.append(data[i])
                remember(i)
                i += 1
        out[flag_pos] = flags
    return bytes(out)


def lzss_decompress(src: bytes, raw_size: int) -> bytes:
    out = bytearray()
    i = 0
    n = len(src)
    while i < n and len(out) < raw_size:
        flags = src[i]
        i += 1
        for bit in range(8):
            if len(out) >= raw_size or i >= n:
                break
            if (flags >> bit) & 1 == 0:
                out.append(src[i])
                i += 1
            else:
                if i + 1 >= n:
                    raise ValueError("truncated LZSS stream")
                b0, b1 = src[i], src[i + 1]
                i += 2
                offset = ((b1 & 0x0F) << 8 | b0) + 1
                length = (b1 >> 4) + 3
                if offset > len(out):
                    raise ValueError("invalid LZSS offset")
                for _ in range(length):
                    out.append(out[-offset])
    if i != n or len(out) != raw_size:
        raise ValueError("bad LZSS output size")
    return bytes(out)


def make_header(entry: int, load_addr: int, raw_size: int, comp_size: int,
                comp_type: int, raw_crc: int) -> bytes:
    first = struct.pack(HDR_FMT, MAGIC, VERSION, entry, load_addr,
                        raw_size, comp_size, comp_type, raw_crc)
    return first + struct.pack("<I", crc32(first))


def pack(src_path: str, dst_path: str, entry: int, load_addr: int,
         comp: str) -> None:
    data = open(src_path, "rb").read()
    if comp == "raw":
        payload = data
        comp_type = COMP_RAW
    else:
        payload = lzss_compress(data)
        comp_type = COMP_LZSS
    header = make_header(entry, load_addr, len(data), len(payload),
                         comp_type, crc32(data))
    with open(dst_path, "wb") as f:
        f.write(header)
        f.write(payload)
    print(f"wrote {dst_path}: raw {len(data)} -> {len(payload)} bytes, "
          f"type={comp}, crc={crc32(data):#08x}")


def unpack(src_path: str, dst_path: str) -> None:
    image = open(src_path, "rb").read()
    if len(image) < HDR_SIZE:
        raise ValueError("image too short")
    magic, version, entry, load_addr, raw_size, comp_size, comp_type, raw_crc, hdr_crc = \
        struct.unpack(HDR_FULL_FMT, image[:HDR_SIZE])
    if magic != MAGIC:
        raise ValueError("bad magic")
    if version != VERSION:
        raise ValueError("bad version")
    if hdr_crc != crc32(image[:36]):
        raise ValueError("bad header crc")
    if HDR_SIZE + comp_size > len(image):
        raise ValueError("truncated payload")
    payload = image[HDR_SIZE:HDR_SIZE + comp_size]
    if comp_type == COMP_RAW:
        raw = payload
    elif comp_type == COMP_LZSS:
        raw = lzss_decompress(payload, raw_size)
    else:
        raise ValueError("unknown compression")
    if len(raw) != raw_size or crc32(raw) != raw_crc:
        raise ValueError("bad payload crc/size")
    with open(dst_path, "wb") as f:
        f.write(raw)
    print(f"unpacked {dst_path}: {len(raw)} bytes, entry={entry:#x}, "
          f"load={load_addr:#x}")


def info(src_path: str) -> None:
    image = open(src_path, "rb").read()
    if len(image) < HDR_SIZE:
        raise ValueError("image too short")
    magic, version, entry, load_addr, raw_size, comp_size, comp_type, raw_crc, hdr_crc = \
        struct.unpack(HDR_FULL_FMT, image[:HDR_SIZE])
    print(f"magic        {magic!r}")
    print(f"version      {version}")
    print(f"entry        {entry:#010x}")
    print(f"load_addr    {load_addr:#010x}")
    print(f"raw_size     {raw_size}")
    print(f"comp_size    {comp_size}")
    print(f"comp_type    {comp_type} ({'raw' if comp_type == 0 else 'lzss'})")
    print(f"raw_crc32    {raw_crc:#010x}")
    print(f"hdr_crc32    {hdr_crc:#010x} "
          f"({'ok' if hdr_crc == crc32(image[:36]) else 'MISMATCH'})")
    if comp_size > len(image) - HDR_SIZE:
        print("payload      TRUNCATED")
        return
    payload = image[HDR_SIZE:HDR_SIZE + comp_size]
    try:
        raw = payload if comp_type == COMP_RAW else lzss_decompress(payload, raw_size)
        print(f"payload      {'ok' if len(raw) == raw_size and crc32(raw) == raw_crc else 'BAD'}")
    except ValueError as exc:
        print(f"payload      BAD ({exc})")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("pack", help="compress and wrap a raw firmware")
    p.add_argument("input")
    p.add_argument("output")
    p.add_argument("--entry", type=lambda x: int(x, 0), default=0x80001000)
    p.add_argument("--load", type=lambda x: int(x, 0), default=0x80001000)
    p.add_argument("--comp", choices=("raw", "lzss"), default="lzss")

    u = sub.add_parser("unpack", help="validate and unpack an image")
    u.add_argument("input")
    u.add_argument("output")

    i = sub.add_parser("info", help="print image header")
    i.add_argument("input")

    args = ap.parse_args()
    try:
        if args.cmd == "pack":
            pack(args.input, args.output, args.entry, args.load, args.comp)
        elif args.cmd == "unpack":
            unpack(args.input, args.output)
        else:
            info(args.input)
    except (OSError, ValueError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
