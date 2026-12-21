# -*- coding: utf-8 -*-
"""Granular loader bisect: start from the loadable engine image and add one change."""
import ctypes
import ctypes.wintypes as wt
import struct
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
ENGINE = ROOT / "engine_319_clean.bin"
OUT = ROOT / "build" / "bisect2"


def parse(d):
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    n = struct.unpack_from("<H", d, pe + 6)[0]
    optsz = struct.unpack_from("<H", d, pe + 20)[0]
    opt = pe + 24
    st = opt + optsz
    secs = []
    for i in range(n):
        o = st + i * 40
        vs, va, rs, rp = struct.unpack_from("<IIII", d, o + 8)
        secs.append((d[o:o + 8].rstrip(b"\0"), vs, va, rs, rp,
                     struct.unpack_from("<I", d, o + 36)[0]))
    return pe, opt, optsz, st, n, secs


def align(n, a):
    return (n + a - 1) // a * a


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


def build(add_secs, new_entry=None, new_sizeimage=None, strip_relocs=False):
    eng = ENGINE.read_bytes()
    pe, opt, optsz, st, n, secs = parse(eng)
    soh = struct.unpack_from("<I", eng, opt + 60)[0]
    fa = struct.unpack_from("<I", eng, opt + 36)[0]
    out = bytearray(eng[:soh])
    cursor = soh
    placed = []
    allsecs = list(secs) + add_secs
    for (nm, vs, va, rs, rp, ch) in allsecs:
        if rp and rp + rs <= len(eng) and nm != b".dummy":
            data = eng[rp:rp + rs]
        else:
            data = b"\0" * rs
        p = align(cursor, fa)
        out.extend(b"\0" * (p - len(out)))
        out.extend(data)
        out.extend(b"\0" * (align(len(data), fa) - len(data)))
        cursor = p + align(len(data), fa)
        placed.append((nm, vs, va, rs, p, ch))
    struct.pack_into("<H", out, pe + 6, len(allsecs))
    if new_entry is not None:
        struct.pack_into("<I", out, opt + 16, new_entry)
    if new_sizeimage is not None:
        struct.pack_into("<I", out, opt + 56, new_sizeimage)
    if strip_relocs:
        c = struct.unpack_from("<H", out, pe + 22)[0] | 1
        struct.pack_into("<H", out, pe + 22, c)
    for i, (nm, vs, va, rs, p, ch) in enumerate(placed):
        o = st + i * 40
        out[o:o + 8] = nm.ljust(8, b"\0")[:8]
        struct.pack_into("<IIII", out, o + 8, vs, va, align(rs, fa), p)
        struct.pack_into("<I", out, o + 36, ch)
    return bytes(out)


def main():
    OUT.mkdir(parents=True, exist_ok=True)
    cases = {
        "base_untouched": build([]),
        "entry_changed": build([], new_entry=0xE5DC690),
        "sizeimage_bigger": build([], new_sizeimage=0xE682000),
        "one_dummy_sec": build([(b".dummy", 0x1000, 0xE661000, 0x1000, 0, 0x60000020)],
                               new_sizeimage=0xE682000),
        "one_dummy_nosize": build([(b".dummy", 0x1000, 0xE661000, 0x1000, 0, 0x60000020)]),
        "strip_relocs_only": build([], strip_relocs=True),
    }
    for name, data in cases.items():
        p = OUT / (name + ".exe")
        p.write_bytes(data)
        ok, err = run(p)
        print("%-22s file=%d ok=%s err=%d" % (name, len(data), ok, err))


if __name__ == "__main__":
    main()
