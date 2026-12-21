# -*- coding: utf-8 -*-
# Print the RVA for each VA given on the command line, plus the first bytes.
import sys, struct

path = r"D:\BaiduNetdiskDownload\使命召唤OL\CODOL_DEDICATED_319_20261130\engine_319_clean.bin"
d = open(path, "rb").read()
for arg in sys.argv[1:]:
    va = int(arg, 16)
    rva = va - 0x400000
    print("%08X -> RVA %08X : %s" % (va, rva, d[rva:rva + 16].hex(" ")))
