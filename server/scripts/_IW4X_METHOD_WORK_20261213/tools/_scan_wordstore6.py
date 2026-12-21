# -*- coding: utf-8 -*-
# Scan for 16-bit stores to [reg+6] (66 89 /r with modrm mod=01 disp8=06)
# and 16-bit immediate stores (66 c7 40/41/.. 06 imm16), inside a VA range.
import sys
path = sys.argv[1]
lo = int(sys.argv[2], 0)
hi = int(sys.argv[3], 0)
d = open(path, 'rb').read()
base = 0x400000
pat_disps = {0x40,0x41,0x42,0x43,0x44,0x45,0x46,0x47,0x80,0x81,0x82,0x83,0x84,0x85,0x86,0x87}
def is_store16(i):
    # 66 89 /r ; modrm mod=01 (0x40-0x7f) disp8 follows, or mod=00 [reg+6] is impossible for disp8
    if d[i]==0x66 and d[i+1]==0x89:
        m=d[i+2]
        if 0x40 <= m <= 0x7f and d[i+3]==0x06:
            return 'mov word [reg+6], srcreg (modrm %02X)'%m
    if d[i]==0x66 and d[i+1]==0xc7:
        m=d[i+2]
        if m in pat_disps and d[i+3]==0x06:
            return 'mov word [reg+6], imm16 (modrm %02X)'%m
    return None
n=0
for i in range(lo, min(hi,len(d)-8)):
    r=is_store16(i)
    if r:
        print('VA 0x%08X  %s  bytes=%s'%(base+i, r, d[i:i+6].hex()))
        n+=1
        if n>60: break
print('total', n)
