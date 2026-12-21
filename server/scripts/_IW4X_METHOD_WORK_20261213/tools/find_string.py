# -*- coding: utf-8 -*-
# Find a UTF-16LE and an ANSI/GBK-ish byte pattern in a PE image, report RVAs.
import sys, struct

path = sys.argv[1]
needle = sys.argv[2]
encs = sys.argv[3].split(",") if len(sys.argv) > 3 else ["utf-16le"]

d = open(path, "rb").read()
pe = struct.unpack_from("<I", d, 0x3C)[0]
nsec = struct.unpack_from("<H", d, pe + 6)[0]
optsz = struct.unpack_from("<H", d, pe + 20)[0]
base = struct.unpack_from("<I", d, pe + 24 + 28)[0]
secs = []
off = pe + 24 + optsz
for k in range(nsec):
    vs, va, rs, rp = struct.unpack_from("<IIII", d, off + k * 40 + 8)
    secs.append((va, vs, rp, rs))

def o2rva(o):
    for va, vs, rp, rs in secs:
        if rp <= o < rp + rs:
            return va + (o - rp)
    return None

for enc in encs:
    pat = needle.encode(enc)
    start = 0
    hits = 0
    while True:
        i = d.find(pat, start)
        if i < 0:
            break
        rva = o2rva(i)
        print("%-9s off=0x%X rva=%s" % (enc, i, ("0x%X" % rva) if rva is not None else "?"))
        hits += 1
        start = i + 1
        if hits > 20:
            break
    if hits == 0:
        print("%-9s not found" % enc)
