# -*- coding: utf-8 -*-
"""Bisect which header change makes the loader reject the merged image."""
import ctypes
import ctypes.wintypes as wt
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ENGINE = ROOT / "engine_319_clean.bin"
HOST = ROOT / "build" / "Release" / "codol_dedi.exe"
OUT = ROOT / "build" / "bisect"
HOST_RVA = 0x00E660000


def parse(d):
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    n = struct.unpack_from("<H", d, pe + 6)[0]
    optsz = struct.unpack_from("<H", d, pe + 20)[0]
    opt = pe + 24
    st = opt + optsz
    secs = []
    for i in range(n):
        o = st + i * 40
        nm = d[o:o + 8].rstrip(b"\0")
        vs, va, rs, rp = struct.unpack_from("<IIII", d, o + 8)
        ch = struct.unpack_from("<I", d, o + 36)[0]
        secs.append({"name": nm, "va": va, "vs": vs, "rs": rs, "rp": rp, "ch": ch})
    return {"pe": pe, "opt": opt, "optsz": optsz, "n": n, "st": st, "secs": secs,
            "imagebase": struct.unpack_from("<I", d, opt + 28)[0],
            "sizeimage": struct.unpack_from("<I", d, opt + 56)[0],
            "sizeheaders": struct.unpack_from("<I", d, opt + 60)[0],
            "filealign": struct.unpack_from("<I", d, opt + 36)[0],
            "entry": struct.unpack_from("<I", d, opt + 16)[0],
            "dirs": [struct.unpack_from("<II", d, opt + 96 + i * 8) for i in range(16)]}


def align(n, a):
    return (n + a - 1) // a * a


def r2o(p, rva):
    for s in p["secs"]:
        if s["va"] <= rva < s["va"] + max(s["vs"], s["rs"]):
            return s["rp"] + (rva - s["va"])
    return None


def build(host_data, patch_imports=True, subsystem=None, strip_relocs=True, keep_dirs=False):
    eng = ENGINE.read_bytes()
    hp = parse(host_data)
    ep = parse(eng)
    host = bytearray(host_data)

    if patch_imports:
        imp, _ = hp["dirs"][1]
        off = r2o(hp, imp)
        i = 0
        while True:
            o = off + i * 20
            oft, ts, fc, name, ft = struct.unpack_from("<IIIII", host, o)
            if not any((oft, ts, fc, name, ft)):
                break
            struct.pack_into("<I", host, o, oft + HOST_RVA if oft else 0)
            struct.pack_into("<I", host, o + 12, name + HOST_RVA)
            struct.pack_into("<I", host, o + 16, ft + HOST_RVA if ft else 0)
            for tr in (oft, ft):
                if not tr:
                    continue
                to = r2o(hp, tr)
                k = 0
                while True:
                    v = struct.unpack_from("<I", host, to + k * 4)[0]
                    if v == 0:
                        break
                    if not (v & 0x80000000):
                        struct.pack_into("<I", host, to + k * 4, v + HOST_RVA)
                    k += 1
            i += 1

    hsecs = [s for s in hp["secs"] if s["name"] not in (b".rsrc", b".reloc")]
    secs = list(ep["secs"]) + [dict(s, va=s["va"] + HOST_RVA) for s in hsecs]
    fa = ep["filealign"]
    soh = ep["sizeheaders"]
    out = bytearray(eng[:soh])
    cursor = soh
    placed = []
    for s in secs:
        if s in ep["secs"]:
            data = eng[s["rp"]:s["rp"] + s["rs"]]
        else:
            hs = hsecs[[i for i, h in enumerate(hsecs) if h["va"] + HOST_RVA == s["va"]][0]]
            data = bytes(host[hs["rp"]:hs["rp"] + hs["rs"]])
        rp = align(cursor, fa)
        out.extend(b"\0" * (rp - len(out)))
        pad = align(len(data), fa)
        out.extend(data)
        out.extend(b"\0" * (pad - len(data)))
        cursor = rp + pad
        placed.append((s, rp, pad))
    pe, opt = ep["pe"], ep["opt"]
    struct.pack_into("<H", out, pe + 6, len(secs))
    struct.pack_into("<I", out, opt + 16, HOST_RVA + hp["entry"])
    struct.pack_into("<I", out, opt + 56,
                     align(max(ep["sizeimage"], HOST_RVA + hp["sizeimage"]), 0x1000))
    if strip_relocs:
        c = struct.unpack_from("<H", out, pe + 22)[0] | 1
        struct.pack_into("<H", out, pe + 22, c)
    if subsystem is not None:
        struct.pack_into("<H", out, opt + 68, subsystem)
    if not keep_dirs:
        for i in range(16):
            struct.pack_into("<II", out, opt + 96 + i * 8, 0, 0)
        if patch_imports:
            imp, sz = hp["dirs"][1]
            struct.pack_into("<II", out, opt + 96 + 8, HOST_RVA + imp, sz)
    for i, (s, rp, pad) in enumerate(placed):
        o = ep["st"] + i * 40
        out[o:o + 8] = s["name"].ljust(8, b"\0")[:8]
        struct.pack_into("<IIII", out, o + 8, s["vs"], s["va"], pad, rp)
        struct.pack_into("<I", out, o + 36, s["ch"])
    return bytes(out)


def run(path):
    k = ctypes.WinDLL("kernel32", use_last_error=True)

    class SI(ctypes.Structure):
        _fields_ = [("cb", wt.DWORD), ("a", wt.LPWSTR), ("b", wt.LPWSTR), ("c", wt.LPWSTR),
                    ("d1", wt.DWORD), ("d2", wt.DWORD), ("d3", wt.DWORD), ("d4", wt.DWORD),
                    ("d5", wt.DWORD), ("d6", wt.DWORD), ("d7", wt.DWORD), ("d8", wt.DWORD),
                    ("w", wt.WORD), ("cb2", wt.WORD), ("r2", ctypes.c_void_p),
                    ("h1", wt.HANDLE), ("h2", wt.HANDLE), ("h3", wt.HANDLE)]

    class PI(ctypes.Structure):
        _fields_ = [("p", wt.HANDLE), ("t", wt.HANDLE), ("pid", wt.DWORD), ("tid", wt.DWORD)]

    s = SI(); s.cb = ctypes.sizeof(s); pi = PI()
    cmd = ctypes.create_unicode_buffer(str(path))
    ok = k.CreateProcessW(None, cmd, None, None, False, 4, None, None,
                          ctypes.byref(s), ctypes.byref(pi))
    err = ctypes.get_last_error()
    if ok:
        k.TerminateProcess(pi.p, 0); k.CloseHandle(pi.p); k.CloseHandle(pi.t)
    return ok, err


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    host = HOST.read_bytes()
    variants = {
        "v0_noimport_nopatch": build(host, patch_imports=False),
        "v1_noimport_patched": build(host, patch_imports=True),
        "v2_import_nosubsys": build(host, patch_imports=True, subsystem=2),
    }
    for name, data in variants.items():
        p = OUT / (name + ".exe")
        p.write_bytes(data)
        ok, err = run(p)
        print("%-24s file=%d ok=%s err=%d" % (name, len(data), ok, err))


if __name__ == "__main__":
    sys.exit(main())
