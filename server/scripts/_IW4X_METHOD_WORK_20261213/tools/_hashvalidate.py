import struct

d = open('engine_319_clean.bin', 'rb').read()
BASE = 0x400000
END = BASE + 0xE659000
BUCK = 0x1E2D338 - BASE
ENT = 0x239B120 - BASE
NBUCK = 120000
MAXIDX = 0x1D4C0

def read(u): return struct.unpack('<I', d[u:u+4])[0]

def h(name_bytes, typ, mode):
    x = typ & 0xFFFFFFFF
    for ch in name_bytes:
        c = ch
        if mode == 'lower' and 0x41 <= c <= 0x5A: c += 0x20
        if mode == 'upper' and 0x61 <= c <= 0x7A: c -= 0x20
        if c == 0: break
        if c == 0x5C: c = 0x2F
        x = (c + x * 31) & 0xFFFFFFFF
    return x % NBUCK

def entry(idx):
    o = ENT + idx * 28
    return read(o), read(o+8), read(o+20)

def cstr(va):
    if va < BASE or va >= END: return None
    o = va - BASE
    e = o
    while e < len(d) and e - o < 60 and d[e] != 0: e += 1
    b = d[o:e]
    if len(b) < 2 or any(c < 0x20 or c > 0x7E for c in b): return None
    return b

# collect a few entries with an in-image ascii name at +0 or +0x30 or +4
samples = []
for idx in range(MAXIDX):
    t, p, n1 = entry(idx)
    if p == 0 or p < BASE or p >= END: continue
    for off in (0x00, 0x30, 0x04, 0x10):
        s = cstr(read(p - BASE + off))
        if s:
            samples.append((idx, t, s))
            break
    if len(samples) >= 8: break

print('samples with in-image name:', len(samples))
for idx, t, s in samples:
    line = 'idx=%d type=0x%x name=%r' % (idx, t, s)
    for mode in ('lower', 'upper'):
        b = h(s, t, mode)
        v = read(BUCK + b * 4); steps = 0; hit = False
        while v and steps < 60:
            if v == idx: hit = True; break
            v = entry(v)[2]; steps += 1
        line += ' | %s b=%d hit=%s' % (mode, b, hit)
    print(line)
