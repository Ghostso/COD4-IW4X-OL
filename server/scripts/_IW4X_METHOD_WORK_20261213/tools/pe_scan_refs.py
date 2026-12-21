# -*- coding: utf-8 -*-
"""PE-aware reference scanner for codol_dedi.exe.

Usage:
  python -I tools/pe_scan_refs.py <exe> sections
  python -I tools/pe_scan_refs.py <exe> imm <hexVA> [<hexVA> ...]
  python -I tools/pe_scan_refs.py <exe> range <loVA> <hiVA>
  python -I tools/pe_scan_refs.py <exe> read <hexVA> <len>
"""
import struct
import sys

try:
    import capstone
    HAVE_CS = True
except Exception:
    HAVE_CS = False


def parse_pe(d):
    pe = struct.unpack_from("<I", d, 0x3C)[0]
    if d[pe:pe + 4] != b"PE\0\0":
        raise SystemExit("no PE")
    nsec = struct.unpack_from("<H", d, pe + 6)[0]
    optsz = struct.unpack_from("<H", d, pe + 20)[0]
    base = struct.unpack_from("<I", d, pe + 24 + 28)[0]
    secs = []
    off = pe + 24 + optsz
    for k in range(nsec):
        name = d[off + k * 40: off + k * 40 + 8].rstrip(b"\0").decode("latin1")
        vs, va, rs, rp = struct.unpack_from("<IIII", d, off + k * 40 + 8)
        ch = struct.unpack_from("<I", d, off + k * 40 + 36)[0]
        secs.append(dict(name=name, vs=vs, va=va, rs=rs, rp=rp, ch=ch))
    return base, secs


def rva2off(secs, rva):
    for s in secs:
        if s["va"] <= rva < s["va"] + max(s["vs"], s["rs"]):
            delta = rva - s["va"]
            if delta < s["rs"]:
                return s["rp"] + delta
    return None


def off2rva(secs, off):
    for s in secs:
        if s["rp"] <= off < s["rp"] + s["rs"]:
            return s["va"] + (off - s["rp"])
    return None


def sec_of_rva(secs, rva):
    for s in secs:
        if s["va"] <= rva < s["va"] + max(s["vs"], s["rs"]):
            return s["name"]
    return "?"


def main():
    d = open(sys.argv[1], "rb").read()
    base, secs = parse_pe(d)
    cmd = sys.argv[2]
    print("image base 0x%08X  file 0x%X" % (base, len(d)))
    if cmd == "sections":
        for s in secs:
            print("%-10s va=0x%08X vs=0x%08X rs=0x%08X rp=0x%08X ch=0x%08X VA=[0x%08X,0x%08X)"
                  % (s["name"], s["va"], s["vs"], s["rs"], s["rp"], s["ch"],
                     base + s["va"], base + s["va"] + max(s["vs"], s["rs"])))
        return
    if cmd == "read":
        va = int(sys.argv[3], 16)
        ln = int(sys.argv[4], 16) if len(sys.argv) > 4 else 64
        o = rva2off(secs, va - base)
        if o is None:
            print("not mapped")
            return
        b = d[o:o + ln]
        for i in range(0, len(b), 16):
            print("%08X  %s" % (va + i, " ".join("%02X" % x for x in b[i:i + 16])))
        return

    if cmd == "imm":
        targets = [int(x, 16) for x in sys.argv[3:]]
        for t in targets:
            pat = struct.pack("<I", t)
            print("=== imm32 0x%08X ===" % t)
            start = 0
            hits = 0
            while True:
                i = d.find(pat, start)
                if i < 0:
                    break
                start = i + 1
                rva = off2rva(secs, i)
                if rva is None:
                    continue
                hits += 1
                va = base + rva
                sec = sec_of_rva(secs, rva)
                prev = d[max(0, i - 2):i]
                kind = ""
                if prev == b"\xff\x15": kind = "CALL[abs]"
                elif prev == b"\xff\x25": kind = "JMP[abs]"
                elif prev == b"\xff\x35": kind = "PUSH[abs]"
                elif prev == b"\x8b\x05": kind = "MOV EAX,[abs]"
                elif prev[:1] == b"\x8b" and prev[1:2] in (b"\x0d", b"\x15", b"\x1d", b"\x35", b"\x3d"): kind = "MOV reg,[abs]"
                elif prev[:1] == b"\x68": kind = "PUSH imm32"
                print("  %-8s VA=0x%08X fileoff=0x%08X %-12s ctx=%s"
                      % (sec, va, i, kind, d[max(0, i - 6):i + 6].hex()))
            print("  hits=%d" % hits)
        return

    if cmd == "range":
        lo = int(sys.argv[3], 16)
        hi = int(sys.argv[4], 16)
        print("=== imm32 in [0x%08X,0x%08X) ===" % (lo, hi))
        hits = 0
        # scan every section
        for s in secs:
            raw = d[s["rp"]:s["rp"] + s["rs"]]
            for i in range(0, len(raw) - 4):
                v = struct.unpack_from("<I", raw, i)[0]
                if lo <= v < hi:
                    rva = s["va"] + i
                    print("  %-8s VA=0x%08X val=0x%08X ctx=%s"
                          % (s["name"], base + rva, v, raw[max(0, i - 6):i + 6].hex()))
                    hits += 1
                    if hits > 400:
                        print("  ...>400")
                        return
        print("  hits=%d" % hits)
        return

    if cmd in ("call", "rel"):
        # direct call/jmp rel32 targets inside [lo,hi)
        lo = int(sys.argv[3], 16)
        hi = int(sys.argv[4], 16)
        print("=== rel32 call/jmp targets in [0x%08X,0x%08X) ===" % (lo, hi))
        hits = 0
        for s in secs:
            raw = d[s["rp"]:s["rp"] + s["rs"]]
            for i in range(len(raw) - 5):
                if raw[i] in (0xE8, 0xE9):
                    rel = struct.unpack_from("<i", raw, i + 1)[0]
                    tgt = (base + s["va"] + i + 5 + rel) & 0xFFFFFFFF
                    if lo <= tgt < hi:
                        print("  %-8s at VA=0x%08X %s -> 0x%08X"
                              % (s["name"], base + s["va"] + i, "call" if raw[i] == 0xE8 else "jmp", tgt))
                        hits += 1
                        if hits > 400:
                            return
        print("  hits=%d" % hits)
        return

    print("unknown cmd")


if __name__ == "__main__":
    main()
