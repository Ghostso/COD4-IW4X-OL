import struct, sys
path = sys.argv[1]
target = int(sys.argv[2], 16)
d = open(path, 'rb').read()
pat = struct.pack('<I', target)
i = 0; hits = []
while True:
    i = d.find(pat, i)
    if i < 0: break
    hits.append(i); i += 1
print("count", len(hits))
for h in hits[:80]:
    print(hex(h), d[max(0, h-10):h+10].hex())
