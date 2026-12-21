# -*- coding: utf-8 -*-
"""Merge the host code into the engine image *without adding PE sections*.

The Windows loader accepted the unmodified engine image but rejected every
variant that added an eighth section header (verified by bisection, see
tools/bisect2.py).  So the host is placed inside the tail of the engine's last
section (.tp3, RVA 0xE5D7000): that section only has 0x6000 raw bytes but a
VirtualSize of 0x82000, and the image ends at 0xE659000, leaving 393 KB of
address space after it.

    host linked at /BASE:0x0EA00000, embedded at RVA 0xE600000
    (0x400000 + 0xE600000 = 0xEA000000, so absolute addresses stay valid)

Only RVAs stored in loader-interpreted structures (import descriptors, thunks,
TLS directory) are shifted by HOST_RVA.
"""
from __future__ import annotations
import argparse
import os
import struct
from pathlib import Path

HOST_RVA = 0x00E600000
ENGINE_BASE = 0x00400000
FINAL_BASE = 0x00400000


def parse_pe(d: bytes) -> dict:
    if d[:2] != b"MZ":
        raise SystemExit("not MZ")
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    if d[pe:pe + 4] != b"PE\0\0":
        raise SystemExit("no PE signature")
    mach, nsec = struct.unpack_from("<HH", d, pe + 4)
    opt_size = struct.unpack_from("<H", d, pe + 20)[0]
    opt = pe + 24
    entry = struct.unpack_from("<I", d, opt + 16)[0]
    imagebase = struct.unpack_from("<I", d, opt + 28)[0]
    sect_align, file_align = struct.unpack_from("<II", d, opt + 32)
    size_image, size_headers = struct.unpack_from("<II", d, opt + 56)
    nrva = struct.unpack_from("<I", d, opt + 92)[0]
    dirs = [struct.unpack_from("<II", d, opt + 96 + i * 8) for i in range(min(nrva, 16))]
    st = opt + opt_size
    secs = []
    for i in range(nsec):
        o = st + i * 40
        secs.append({"name": d[o:o + 8].rstrip(b"\0"),
                     "vs": struct.unpack_from("<I", d, o + 8)[0],
                     "va": struct.unpack_from("<I", d, o + 12)[0],
                     "rs": struct.unpack_from("<I", d, o + 16)[0],
                     "rp": struct.unpack_from("<I", d, o + 20)[0],
                     "ch": struct.unpack_from("<I", d, o + 36)[0]})
    return {"pe": pe, "opt": opt, "opt_size": opt_size, "nsec": nsec, "entry": entry,
            "imagebase": imagebase, "sect_align": sect_align, "file_align": file_align,
            "size_image": size_image, "size_headers": size_headers,
            "dirs": dirs, "secs": secs, "sec_tab": st}


def align(n: int, a: int) -> int:
    return (n + a - 1) // a * a


def rva2off(pe: dict, rva: int) -> int | None:
    for s in pe["secs"]:
        if s["va"] <= rva < s["va"] + max(s["vs"], s["rs"]):
            return s["rp"] + (rva - s["va"])
    return None


def patch_host(host: bytearray, hp: dict, delta: int) -> None:
    imp_rva, imp_size = hp["dirs"][1] if len(hp["dirs"]) > 1 else (0, 0)
    if imp_rva:
        off = rva2off(hp, imp_rva)
        if off is None:
            raise SystemExit("host import directory outside sections")
        i = 0
        while True:
            o = off + i * 20
            oft, ts, fc, name_rva, ft = struct.unpack_from("<IIIII", host, o)
            if not any((oft, ts, fc, name_rva, ft)):
                break
            struct.pack_into("<I", host, o + 0, oft + delta if oft else 0)
            struct.pack_into("<I", host, o + 12, name_rva + delta)
            struct.pack_into("<I", host, o + 16, ft + delta if ft else 0)
            for thunk_rva in (oft, ft):
                if not thunk_rva:
                    continue
                toff = rva2off(hp, thunk_rva)
                if toff is None:
                    raise SystemExit("host thunk array outside sections")
                k = 0
                while True:
                    v = struct.unpack_from("<I", host, toff + k * 4)[0]
                    if v == 0:
                        break
                    if not (v & 0x80000000):
                        struct.pack_into("<I", host, toff + k * 4, v + delta)
                    k += 1
            i += 1
            if i > 512:
                raise SystemExit("import descriptor chain too long")

    tls_rva, tls_size = hp["dirs"][9] if len(hp["dirs"]) > 9 else (0, 0)
    if tls_rva:
        off = rva2off(hp, tls_rva)
        if off is None:
            raise SystemExit("host TLS directory outside sections")
        for field in (0, 4, 8, 12):
            v = struct.unpack_from("<I", host, off + field)[0]
            if v:
                struct.pack_into("<I", host, off + field, v + delta)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", type=Path, required=True)
    ap.add_argument("--host", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    a = ap.parse_args()

    eng = a.engine.read_bytes()
    host = bytearray(a.host.read_bytes())
    ep = parse_pe(eng)
    hp = parse_pe(host)

    if ep["imagebase"] != ENGINE_BASE:
        raise SystemExit("engine image base is %#x" % ep["imagebase"])
    if hp["imagebase"] != FINAL_BASE + HOST_RVA:
        raise SystemExit("host was not linked at %#x (got %#x)"
                         % (FINAL_BASE + HOST_RVA, hp["imagebase"]))

    patch_host(host, hp, HOST_RVA)

    # host sections we carry: drop .rsrc (manifest) and .reloc (fixed base)
    host_secs = [s for s in hp["secs"] if s["name"] not in (b".rsrc", b".reloc")]
    tail = ep["secs"][-1]
    tail_va = tail["va"]
    # The tail must cover the original tail data and every host section we
    # actually carry.  Using the host's SizeOfImage instead would also reserve
    # space for sections that are dropped below (.rsrc/.reloc), and the tail is
    # at its 0x98000 hard limit.
    host_end = max(HOST_RVA + s["va"] + s["vs"] for s in host_secs) if host_secs else HOST_RVA
    # Sections are copied by raw size, which can exceed vsize (e.g. .fptable
    # vs=0x80 rs=0x200): round up to the section alignment so every carried
    # section fits.
    tail_end = max(tail_va + tail["vs"], host_end)
    tail_end = (tail_end + 0xFFF) & ~0xFFF
    if HOST_RVA < tail_va:
        raise SystemExit("HOST_RVA is below the tail section")
    vs = tail_end - tail_va
    # Hard limit: a merged tail larger than 0x98000 makes Com_Init fail at
    # 0xBECB10 deterministically.  Fail the build here instead of producing an
    # exe that cannot boot.
    if vs > 0x98000:
        raise SystemExit("tail vsize %#x exceeds the 0x98000 limit (Com_Init "
                         "would fail at 0xBECB10); move large tables/buffers "
                         "to heap allocation" % vs)

    buf = bytearray(vs)
    orig = eng[tail["rp"]:tail["rp"] + tail["rs"]]
    buf[:len(orig)] = orig
    for s in host_secs:
        off = HOST_RVA + s["va"] - tail_va
        data = host[s["rp"]:s["rp"] + s["rs"]]
        if off + len(data) > len(buf):
            raise SystemExit("host section %r does not fit in the tail" % s["name"])
        buf[off:off + len(data)] = data

    file_align = ep["file_align"] or 0x1000
    sec_align = ep["sect_align"] or 0x1000
    raw_padded = align(len(buf), file_align)
    buf.extend(b"\0" * (raw_padded - len(buf)))

    # keep all original bytes except the tail section's raw data, then append the new tail
    out = bytearray(eng[:ep["size_headers"]])
    cursor = ep["size_headers"]
    placed = []
    for s in ep["secs"]:
        if s is tail:
            rp = align(cursor, file_align)
            out.extend(b"\0" * (rp - len(out)))
            out.extend(buf)
            cursor = rp + len(buf)
            placed.append(dict(s, rp=rp, rs=raw_padded, vs=vs))
        else:
            data = eng[s["rp"]:s["rp"] + s["rs"]]
            rp = align(cursor, file_align)
            out.extend(b"\0" * (rp - len(out)))
            pad = align(len(data), file_align)
            out.extend(data)
            out.extend(b"\0" * (pad - len(data)))
            cursor = rp + pad
            placed.append(dict(s, rp=rp, rs=pad))

    pe, opt = ep["pe"], ep["opt"]
    struct.pack_into("<I", out, opt + 16, HOST_RVA + hp["entry"])
    new_size = align(max(ep["size_image"], tail_end), sec_align)
    struct.pack_into("<I", out, opt + 56, new_size)
    struct.pack_into("<H", out, opt + 68, 3)  # console subsystem
    for i in range(16):
        struct.pack_into("<II", out, opt + 96 + i * 8, 0, 0)
    imp_rva, imp_size = hp["dirs"][1] if len(hp["dirs"]) > 1 else (0, 0)
    if imp_rva:
        struct.pack_into("<II", out, opt + 96 + 8, HOST_RVA + imp_rva, imp_size)
    # The engine's TLS directory must be restored: Com_Init_Try_Block (RVA 0xFD9B0)
    # hard-reads TLS slot 0 via fs:[0x2c] -> [eax] -> [ecx+0x10].
    tls_rva, tls_size = ep["dirs"][9] if len(ep["dirs"]) > 9 else (0, 0)
    if tls_rva:
        struct.pack_into("<II", out, opt + 96 + 9 * 8, tls_rva, tls_size)

    for i, s in enumerate(placed):
        o = ep["sec_tab"] + i * 40
        out[o:o + 8] = s["name"].ljust(8, b"\0")[:8]
        struct.pack_into("<IIII", out, o + 8, s["vs"], s["va"], s["rs"], s["rp"])
        struct.pack_into("<I", out, o + 36, s["ch"])

    a.out.parent.mkdir(parents=True, exist_ok=True)
    # Write a sibling temp file and replace atomically: a merge that dies
    # half-way must not leave a truncated codol_dedi.exe that later scripts
    # would happily launch (they only Test-Path it).
    tmp = a.out.with_name(a.out.name + ".tmp")
    tmp.write_bytes(bytes(out))
    os.replace(tmp, a.out)
    print("merged -> %s" % a.out)
    print("  file        : %d bytes" % len(out))
    print("  image base  : %#x  size=%#x  entry=%#x"
          % (FINAL_BASE, new_size, HOST_RVA + hp["entry"]))
    print("  host rva    : %#x (inside the tail section, no new sections)" % HOST_RVA)
    print("  tail section: rva=%#x vsize=%#x raw=%#x"
          % (tail_va, vs, raw_padded))
    for i, s in enumerate(placed):
        print("    [%2d] %-8s rva=%#010x vsize=%#010x raw=%#010x ptr=%#010x"
              % (i, s["name"].decode("latin1"), s["va"], s["vs"], s["rs"], s["rp"]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
