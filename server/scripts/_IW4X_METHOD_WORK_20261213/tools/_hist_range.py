import struct, sys, re
from collections import Counter
p = r'D:\BaiduNetdiskDownload\使命召唤OL\CODOL_DEDICATED_319_20261130\build\bin\codol_dedi.exe'
d = open(p, 'rb').read()
base = 0x400000
# histogram 4-byte values in a VA range, appearing anywhere (approx to disp32 refs)
lo = int(sys.argv[1], 16); hi = int(sys.argv[2], 16)
b = sys.argv[3].encode() if len(sys.argv) > 3 else None
c = Counter()
i = 0
n = len(d)
while i < n - 4:
    v = struct.unpack_from('<I', d, i)[0]
    if lo <= v < hi:
        c[v] += 1
        i += 4
    else:
        i += 1
for v, cnt in c.most_common(80):
    print(cnt, hex(v), 'off_from_lo=0x%x' % (v - lo))
