import struct, sys, re
path = sys.argv[1]
d = open(path, 'rb').read()
targets = {int(x,16) for x in sys.argv[2:]}
hits = {t: [] for t in targets}
cur = 0
while True:
    i = d.find(b'\xe8', cur)
    if i < 0: break
    cur = i+1
    if i+5 > len(d): break
    rel = struct.unpack_from('<i', d, i+1)[0]
    tgt = 0x400000 + i + 5 + rel
    if tgt in targets:
        hits[tgt].append(i)
for t in sys.argv[2:]:
    T = int(t,16)
    print("=== call target VA 0x%08X : %d hits" % (T, len(hits[T])))
    for off in hits[T][:100]:
        print("   call at fileoff/RVA 0x%X -> VA 0x%X" % (off, 0x400000+off))
