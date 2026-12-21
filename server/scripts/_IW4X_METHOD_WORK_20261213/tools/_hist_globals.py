import re, sys
from collections import Counter
path = sys.argv[1]
txt = open(path, encoding='utf-8', errors='replace').read()
addrs = re.findall(r'\[(0x[0-9a-f]+)\]', txt)
c = Counter(a for a in addrs if 0x03140000 <= int(a, 16) < 0x03144000)
for a, n in c.most_common(60):
    print(n, a, 'off_from_3140000=0x%x' % (int(a, 16) - 0x3140000))
import sys
sys.exit(0)
for a, n in c.most_common(50):
    print(n, a)
