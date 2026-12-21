# -*- coding: utf-8 -*-
"""Shrink the merged host image without changing its virtual layout.

The linker merges .text/.rdata/.data into the 241 MB .eng arena because that
is what makes .eng land at RVA 0x1000 (see CMakeLists.txt).  Consequently the
built file contains 241 MB of zeros before the real code.

This tool splits that one section into two PE sections at the arena boundary:

    .eng   RVA 0x1000      VS 0xE658000   Raw 0    (BSS, RWX)
    .host  RVA 0xE659000   VS rest        Raw rest (our code/data)

Every virtual address is unchanged, so all absolute references and the entry
point stay valid.  Only the file representation becomes small.
"""
from __future__ import annotations
import argparse
import struct
from pathlib import Path

ARENA_RVA = 0x1000
ARENA_VS = 0x0E658000


def sec_off(d: bytes) -> tuple[int, int, int]:
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    opt = pe + 24
    return pe, opt, opt + struct.unpack_from("<H", d, pe + 20)[0]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--in", dest="src", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    a = ap.parse_args()
    d = bytearray(a.src.read_bytes())
    pe, opt, st = sec_off(d)
    n = struct.unpack_from("<H", d, pe + 6)[0]
    size_of_headers = struct.unpack_from("<I", d, opt + 60)[0]
    file_align = struct.unpack_from("<I", d, opt + 36)[0]

    secs = []
    for i in range(n):
        o = st + i * 40
        name = d[o:o + 8]
        vs, va, rs, rp = struct.unpack_from("<IIII", d, o + 8)
        ch = struct.unpack_from("<I", d, o + 36)[0]
        secs.append({"name": name, "vs": vs, "va": va, "rs": rs, "rp": rp, "ch": ch, "off": o})

    eng = [s for s in secs if s["name"].rstrip(b"\0") == b".eng"]
    if len(eng) != 1:
        raise SystemExit("expected exactly one .eng section")
    eng = eng[0]
    if eng["va"] != ARENA_RVA:
        raise SystemExit(".eng is not at RVA %#x (found %#x)" % (ARENA_RVA, eng["va"]))
    if eng["vs"] < ARENA_VS or eng["rs"] < ARENA_VS:
        raise SystemExit(".eng too small: vs=%#x rs=%#x" % (eng["vs"], eng["rs"]))

    prefix = bytes(d[eng["rp"]:eng["rp"] + ARENA_VS])
    if prefix.count(0) != len(prefix):
        nz = sum(1 for b in prefix if b)
        raise SystemExit("arena prefix is not all zero (%d non-zero bytes) -- refuse" % nz)

    host_vs = eng["vs"] - ARENA_VS
    host_raw = eng["rs"] - ARENA_VS
    host_data = bytes(d[eng["rp"] + ARENA_VS: eng["rp"] + ARENA_VS + host_raw])
    if not any(host_data):
        raise SystemExit("host data is empty -- unexpected layout")

    # need one extra section header
    table_end = st + n * 40
    if table_end + 40 > size_of_headers:
        raise SystemExit("no room in headers for an extra section header")
    if n + 1 > 96:
        raise SystemExit("too many sections")

    # Rewrite raw data sequentially: keep every section except .eng, then append .host.
    out = bytearray(d[:size_of_headers])
    cursor = size_of_headers
    new_entries = []
    for s in secs:
        if s is eng:
            # .eng becomes pure BSS
            new_entries.append({"name": b".eng", "va": ARENA_RVA, "vs": ARENA_VS,
                                "rs": 0, "rp": 0, "ch": 0xE0000020})
            continue
        data = bytes(d[s["rp"]:s["rp"] + s["rs"]])
        rp = (cursor + file_align - 1) // file_align * file_align
        out.extend(b"\0" * (rp - len(out)))
        out.extend(data)
        cursor = rp + len(data)
        new_entries.append({"name": s["name"], "va": s["va"], "vs": s["vs"],
                            "rs": s["rs"], "rp": rp, "ch": s["ch"]})
    # .host carries our code/data, at the exact RVA it already had
    rp = (cursor + file_align - 1) // file_align * file_align
    out.extend(b"\0" * (rp - len(out)))
    out.extend(host_data)
    cursor = rp + len(host_raw)
    new_entries.append({"name": b".host", "va": ARENA_RVA + ARENA_VS,
                        "vs": host_vs, "rs": host_raw, "ch": eng["ch"]})

    struct.pack_into("<H", out, pe + 6, len(new_entries))
    for i, e in enumerate(new_entries):
        o = st + i * 40
        out[o:o + 8] = e["name"].ljust(8, b"\0")
        struct.pack_into("<IIII", out, o + 8, e["vs"], e["va"], e["rs"], e["rp"])
        struct.pack_into("<I", out, o + 36, e["ch"])

    a.out.write_bytes(bytes(out))
    print("split %s -> %s" % (a.src, a.out))
    print("  file   : %d -> %d bytes" % (len(d), len(out)))
    print("  .eng   : rva=%#x vsize=%#x raw=0 (BSS)" % (ARENA_RVA, ARENA_VS))
    print("  .host  : rva=%#x vsize=%#x raw=%#x" % (ARENA_RVA + ARENA_VS, host_vs, host_raw))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
