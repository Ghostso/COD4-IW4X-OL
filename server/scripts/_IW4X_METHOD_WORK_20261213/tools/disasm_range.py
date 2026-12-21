# -*- coding: utf-8 -*-
# Disassemble a VA range of engine_319_clean.bin (sec0 raw ptr == rva).
import sys, capstone

path = sys.argv[1]
start = int(sys.argv[2], 16)
end = int(sys.argv[3], 16)
base = int(sys.argv[4], 16) if len(sys.argv) > 4 else 0x400000

d = open(path, "rb").read()
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.detail = False
code = d[start:end]
n = 0
for ins in md.disasm(code, base + start):
    print("%08X  %-26s %s %s" % (ins.address, ins.bytes.hex(), ins.mnemonic, ins.op_str))
    n += 1
print("-- %d instructions --" % n)
