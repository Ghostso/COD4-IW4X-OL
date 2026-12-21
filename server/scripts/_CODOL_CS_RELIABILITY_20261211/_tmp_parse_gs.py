import struct, sys

p = sys.argv[1]
d = open(p, 'rb').read()
print('len', len(d), 'head', d[:16].hex())
pos = 4
print('type', d[pos]); pos += 1
ver = struct.unpack_from('<I', d, pos)[0]; pos += 4
print('ver', hex(ver))
for i in range(2):
    e = d.index(b'\0', pos); print('str', i, d[pos:e].decode('latin1')); pos = e + 1
print('field4', hex(struct.unpack_from('<I', d, pos)[0])); pos += 4
print('block at', pos, 'tag', d[pos]); pos += 1
cnt = struct.unpack_from('<H', d, pos)[0]; pos += 2
print('count', cnt)
bit = pos * 8; end = pos; prev = -1; ents = []


def rbits(w):
    global bit, end
    v = 0
    for i in range(w):
        if bit % 8 == 0:
            bit = end * 8; end += 1
        v |= ((d[bit // 8] >> (bit % 8)) & 1) << i; bit += 1
    return v


for i in range(cnt):
    seq = rbits(1)
    idx = prev + 1 if seq else rbits(14)
    e = d.index(b'\0', end); val = d[end:e].decode('latin1'); end = e + 1
    ents.append((idx, val)); prev = idx
print('after block end', end, 'tail', len(d) - end)
for idx, val in ents:
    print(idx, repr(val[:200]))
print('tail', d[end:].hex())
