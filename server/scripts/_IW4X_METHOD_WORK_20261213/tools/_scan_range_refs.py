# Fast scan for 4-byte little-endian immediates in [lo, hi).
# Works on the 0x0196xxxx range by searching the two high bytes first.
import sys

path = sys.argv[1]
lo = int(sys.argv[2], 16)
hi = int(sys.argv[3], 16)
d = open(path, 'rb').read()

# high two bytes (bytes[2], bytes[3]) vary only when crossing a 64K boundary
hi_lo = (lo >> 16) & 0xFFFF
hi_hi = ((hi - 1) >> 16) & 0xFFFF
if hi_lo != hi_hi:
    raise SystemExit("range crosses a 64K boundary; split it")

pat = bytes([hi_lo & 0xFF, (hi_lo >> 8) & 0xFF])
print("pattern %s" % pat.hex())

hits = {}
i = 0
while True:
    i = d.find(pat, i)
    if i < 0:
        break
    off = i - 2
    if off >= 0:
        v = int.from_bytes(d[off:off + 4], 'little')
        if lo <= v < hi:
            hits.setdefault(off, []).append(v)
    i += 1

print("total refs:", len(hits))
for off in sorted(hits):
    print("inst_va=%08x vals=%s" % (off + 0x400000,
                                    ",".join("%08x" % v for v in hits[off])))
    print("   %s" % d[max(0, off - 12):off + 12].hex())
