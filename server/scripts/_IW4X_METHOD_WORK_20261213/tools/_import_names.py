import struct, sys
p = sys.argv[1]
lo = int(sys.argv[2], 0) if len(sys.argv) > 2 else 0
hi = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0xffffffff
d = open(p, 'rb').read()
e_lfanew = struct.unpack_from('<I', d, 0x3c)[0]
assert d[e_lfanew:e_lfanew+4] == b'PE\0\0'
opt = e_lfanew + 24
magic = struct.unpack_from('<H', d, opt)[0]
pe32plus = magic == 0x20b
# data dir at opt+96 (PE32) / +112
dd = opt + (112 if pe32plus else 96)
imp_rva, imp_sz = struct.unpack_from('<II', d, dd + 8)
# sections
nsec = struct.unpack_from('<H', d, e_lfanew + 6)[0]
sec = opt + struct.unpack_from('<H', d, e_lfanew + 20)[0]
secs = []
for i in range(nsec):
    o = sec + i * 40
    name = d[o:o+8].rstrip(b'\0').decode('latin1')
    vsize, vaddr, rawsz, rawptr = struct.unpack_from('<IIII', d, o + 8)
    secs.append((name, vaddr, vsize, rawptr, rawsz))
def rva2off(rva):
    for name, vaddr, vsize, rawptr, rawsz in secs:
        if vaddr <= rva < vaddr + max(vsize, rawsz):
            return rawptr + (rva - vaddr)
    return None
def cstr(off):
    end = d.index(b'\0', off)
    return d[off:end].decode('latin1', 'replace')
o = rva2off(imp_rva)
rows = []
while True:
    oft, ts, fc, name_rva, ft = struct.unpack_from('<IIIII', d, o)
    if name_rva == 0:
        break
    dll = cstr(rva2off(name_rva))
    thunk_rva = oft or ft
    to = rva2off(thunk_rva)
    i = 0
    while True:
        v = struct.unpack_from('<I', d, to + i * 4)[0]
        if v == 0:
            break
        if v & 0x80000000:
            nm = '#%d' % (v & 0xffff)
        else:
            nm = cstr(rva2off(v) + 2)
        slot = 0x400000 + ft + i * 4
        if lo <= slot <= hi:
            rows.append((slot, dll, nm))
        i += 1
    o += 20
for slot, dll, nm in sorted(rows):
    print('%08X %-20s %s' % (slot, dll, nm))
print('total in-range:', len(rows), file=sys.stderr)
