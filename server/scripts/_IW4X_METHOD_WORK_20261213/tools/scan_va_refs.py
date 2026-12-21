import struct, sys, os

path = sys.argv[1]
targets = [int(x, 16) for x in sys.argv[2:]]
d = open(path, 'rb').read()
print("file size", len(d))
# sections 0/1/2 have RVA==file offset; only scan-ish whole file but report offsets
for t in targets:
    pat = struct.pack('<I', t)
    hits = []
    start = 0
    while True:
        i = d.find(pat, start)
        if i < 0:
            break
        hits.append(i)
        start = i + 1
    print("=== target VA 0x%08X : %d raw occurrences" % (t, len(hits)))
    for i in hits:
        ctx = d[max(0, i-8):i+8]
        hexs = ' '.join('%02X' % b for b in ctx)
        # classify instruction prefix
        pre = d[i-2:i] if i >= 2 else b''
        kind = ''
        if pre == b'\xff\x15':
            kind = 'CALL[abs]'
        elif pre == b'\xff\x25':
            kind = 'JMP[abs]'
        elif pre == b'\xff\x35':
            kind = 'PUSH[abs]'
        elif pre == b'\x8b\x05':
            kind = 'MOV EAX,[abs]'
        elif pre in (b'\x8b\x0d', b'\x8b\x15', b'\x8b\x1d', b'\x8b\x35', b'\x8b\x3d'):
            kind = 'MOV reg,[abs]'
        print("  fileoff 0x%08X (RVA 0x%08X if <0x2E65000?)  %-14s %s" % (i, i, kind, hexs))
