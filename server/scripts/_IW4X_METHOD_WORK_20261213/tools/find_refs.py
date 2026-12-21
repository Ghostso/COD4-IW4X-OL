# -*- coding: utf-8 -*-
# Find direct call/jmp rel32 targets and push-imm32 references to a VA in a PE image.
import sys, struct

path = sys.argv[1]
targets = set(int(x, 16) for x in sys.argv[2].split(","))

d = open(path, "rb").read()
pe = struct.unpack_from("<I", d, 0x3C)[0]
nsec = struct.unpack_from("<H", d, pe + 6)[0]
optsz = struct.unpack_from("<H", d, pe + 20)[0]
base = struct.unpack_from("<I", d, pe + 24 + 28)[0]
secs = []
off = pe + 24 + optsz
for k in range(nsec):
    name = d[off + k*40: off + k*40 + 8].rstrip(b"\0").decode("latin1")
    vs, va, rs, rp = struct.unpack_from("<IIII", d, off + k*40 + 8)
    secs.append((name, va, vs, rp, rs))

def o2rva(o):
    for name, va, vs, rp, rs in secs:
        if rp <= o < rp + rs:
            return va + (o - rp)
    return None

for name, va, vs, rs, rp in secs:
    raw = d[rp:rp + rs]
    for i in range(len(raw) - 5):
        b = raw[i]
        if b == 0xE8 or b == 0xE9:
            rel = struct.unpack_from("<i", raw, i + 1)[0]
            tgt = (base + va + i + 5 + rel) & 0xFFFFFFFF
            if tgt in targets:
                print("%s %02X at VA 0x%08X -> 0x%08X" % (name, b, base + va + i, tgt))
        if b == 0x68 and i + 5 <= len(raw):
            imm = struct.unpack_from("<I", raw, i + 1)[0]
            if imm in targets:
                print("push imm32 at VA 0x%08X -> 0x%08X" % (base + va + i, imm))
