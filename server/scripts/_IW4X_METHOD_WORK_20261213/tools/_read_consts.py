import struct, sys
p = r'D:\BaiduNetdiskDownload\使命召唤OL\CODOL_DEDICATED_319_20261130\build\bin\codol_dedi.exe'
d = open(p, 'rb').read()
base = 0x400000
vas = [0xde7d50,0xde7c40,0xde7d18,0xde7b98,0xde8178,0xde7ef8,0xde8348,0xde7bb0,
       0xde8150,0xde8148,0xde814c,0xde7e10,0xde7ccc,0xdb0db4,0xde7e1c,0xde7c40]
for va in vas:
    off = va - base
    raw = d[off:off+8]
    dbl = struct.unpack('<d', raw)[0]
    f32 = struct.unpack('<f', raw[:4])[0]
    print(hex(va), 'dbl=%.10g' % dbl, 'f32=%.10g' % f32, raw.hex())
