# -*- coding: utf-8 -*-
"""Build a normalised, loadable engine image for codol_dedi.exe.

Inputs (read-only):
  SRC  : COD OL\\codoMP_client_shipRetail.exe        (packed; sections 1,3,4 plaintext)
  BEST : RE_319_COPY_20261115\\live\\image_best.bin  (section 0 decompressed; file truncated)
  UNP  : LOGIC_319_EXTRACT_20261119\\body\\image\\codoMP_unpacked_146.exe
                                                      (true unpack; full 230 MB section 2,
                                                       verified same build: sec0 differs from
                                                       BEST by 47 bytes, sec6 prefix identical)
  RT   : ROUND2_STATIC_DUMP_...\\client_runtime.bin  (runtime image; only .tvm0 is taken from it)

Output:
  engine_319_clean.bin  -- PE32 image, sections laid out sequentially, raw pointers fixed,
                           ready to be mapped at 0x400000 by the host.

Why each section comes from where:
  sec0  : BEST is the only file with the decompressed engine code (matches runtime 2201/2214 pages)
  sec1,3,4 : SRC stores these uncompressed and they match the runtime image 99.4%-100%
  sec2  : SRC only carries 0x62000 of its 0xDBB1CC0 bytes (packed); UNP has the full section
  sec5  : SRC's .tvm0 is a compressed/encoded form (6% match); runtime holds the decoded 16 KB
  sec6  : SRC carries 0x6000 of 0x82000; UNP has the full section (tail is all zero anyway)
"""
from __future__ import annotations
import argparse
import hashlib
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
SRC = ROOT / "COD OL" / "codoMP_client_shipRetail.exe"
BEST = ROOT / "RE_319_COPY_20261115" / "live" / "image_best.bin"
UNP = ROOT / "LOGIC_319_EXTRACT_20261119" / "body" / "image" / "codoMP_unpacked_146.exe"
RT = (ROOT / "CODOL_LOCAL_ENGINE_CHAIN_20261019" / "logs"
      / "ROUND2_STATIC_DUMP_20261019_203103" / "client_runtime.bin")


def parse_pe(d: bytes):
    if d[:2] != b"MZ":
        raise SystemExit("not MZ")
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    if d[pe:pe + 4] != b"PE\0\0":
        raise SystemExit("no PE signature")
    nsec = struct.unpack_from("<H", d, pe + 6)[0]
    opt = pe + 24
    opt_size = struct.unpack_from("<H", d, pe + 20)[0]
    magic = struct.unpack_from("<H", d, opt)[0]
    file_align = struct.unpack_from("<I", d, opt + 36)[0]
    sect_align = struct.unpack_from("<I", d, opt + 32)[0]
    size_of_image = struct.unpack_from("<I", d, opt + 56)[0]
    size_of_headers = struct.unpack_from("<I", d, opt + 60)[0]
    entry = struct.unpack_from("<I", d, opt + 16)[0]
    image_base = struct.unpack_from("<I", d, opt + 28)[0]
    sec_tab = opt + opt_size
    secs = []
    for i in range(nsec):
        o = sec_tab + i * 40
        name = d[o:o + 8].rstrip(b"\0")
        vs, va, rs, rp = struct.unpack_from("<IIII", d, o + 8)
        ch = struct.unpack_from("<I", d, o + 36)[0]
        secs.append({"name": name, "vs": vs, "va": va, "rs": rs, "rp": rp,
                     "ch": ch, "hdr_off": o})
    return {"pe": pe, "nsec": nsec, "opt": opt, "magic": magic,
            "file_align": file_align, "sect_align": sect_align,
            "size_of_image": size_of_image, "size_of_headers": size_of_headers,
            "entry": entry, "image_base": image_base, "secs": secs, "sec_tab": sec_tab}


def align(n: int, a: int) -> int:
    return (n + a - 1) // a * a


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", type=Path, default=Path(__file__).resolve().parent.parent / "engine_319_clean.bin")
    a = ap.parse_args()

    src = SRC.read_bytes()
    best = BEST.read_bytes()
    unp = UNP.read_bytes()
    rt = RT.read_bytes()
    s = parse_pe(src)
    b = parse_pe(best)
    up = parse_pe(unp)
    if s["magic"] != 0x10B or b["magic"] != 0x10B or up["magic"] != 0x10B:
        raise SystemExit("expected PE32")
    if s["nsec"] != b["nsec"] or up["nsec"] != s["nsec"] or len(s["secs"]) != 7:
        raise SystemExit("unexpected section count")

    fa = s["file_align"]
    if fa == 0:
        raise SystemExit("bad FileAlignment")
    hdr_size = s["size_of_headers"]

    # section payloads
    payloads = []
    for i, sec in enumerate(s["secs"]):
        vs, va = sec["vs"], sec["va"]
        if (up["secs"][i]["va"], up["secs"][i]["vs"]) != (va, vs):
            raise SystemExit("section %d layout mismatch between SRC and UNP" % i)
        if i == 0:
            bs = b["secs"][0]
            data = best[bs["rp"]:bs["rp"] + min(bs["rs"], vs)]
            origin = "BEST sec0"
        elif i == 5:
            # .tvm0: runtime decoded form, 16 KB
            data = rt[va:va + vs]
            origin = "RT .tvm0"
            if len(data) != vs:
                raise SystemExit("RT too short for .tvm0")
        elif i == 2:
            # SRC carries the file-initialised prefix (0x62000 of 0xDBB1CC0); the
            # rest is zero at load and filled by the TP3 runtime.  Use SRC for the
            # prefix (pristine) and UNP (runtime dump) only for the filled tail --
            # UNP's prefix differs by ~1% because it is a live process snapshot.
            us = up["secs"][i]
            keep = min(sec["rs"], vs)
            data = src[sec["rp"]:sec["rp"] + keep] + unp[us["rp"] + keep:us["rp"] + vs]
            origin = "SRC sec2 prefix + UNP sec2 tail"
            if len(data) != vs:
                raise SystemExit("sec2 source too short")
        elif i == 6:
            us = up["secs"][i]
            data = unp[us["rp"]:us["rp"] + min(us["rs"], vs)]
            origin = "UNP sec%d" % i
            if len(data) < min(us["rs"], vs):
                raise SystemExit("UNP too short for sec%d" % i)
        else:
            data = src[sec["rp"]:sec["rp"] + min(sec["rs"], vs)]
            origin = "SRC sec%d" % i
        payloads.append((data, origin))

    # build output: header area, then sections sequentially
    out = bytearray(src[:hdr_size])
    # patch each section header (raw pointer / raw size)
    cursor = align(hdr_size, fa)
    out.extend(b"\0" * (cursor - len(out)))
    new_secs = []
    for i, sec in enumerate(s["secs"]):
        data = payloads[i][0]
        raw_size = align(len(data), fa)
        ptr = cursor
        out.extend(data)
        out.extend(b"\0" * (raw_size - len(data)))
        cursor += raw_size
        new_secs.append((ptr, raw_size))

    for i, sec in enumerate(s["secs"]):
        o = sec["hdr_off"]
        ptr, raw_size = new_secs[i]
        struct.pack_into("<II", out, o + 16, raw_size, ptr)

    # keep section 2's raw size at the real payload length (it is a 230 MB virtual BSS-ish arena)
    out_path = a.out
    out_path.write_bytes(bytes(out))
    sha = hashlib.sha256(bytes(out)).hexdigest().upper()

    print("wrote %s" % out_path)
    print("  size      : %d (0x%X)" % (len(out), len(out)))
    print("  sha256    : %s" % sha)
    print("  imagebase : %#x" % s["image_base"])
    print("  sizeofimg : %#x" % s["size_of_image"])
    print("  entry     : %#x" % s["entry"])
    print("  sections:")
    for i, sec in enumerate(s["secs"]):
        ptr, raw_size = new_secs[i]
        print("    [%d] %-6s RVA=%#010x VS=%#010x Raw=%#010x Ptr=%#010x  <- %s"
              % (i, sec["name"].decode("latin1"), sec["va"], sec["vs"], raw_size, ptr,
                 payloads[i][1]))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
