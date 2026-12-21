# Disassemble raw bytes at a file offset; addresses printed as the runtime VA
# (CODOL TP3 sections keep file offset == runtime VA for unpacked pages).
import sys
import capstone

path = sys.argv[1]
off = int(sys.argv[2], 16)
length = int(sys.argv[3], 16)
d = open(path, "rb").read()
code = d[off:off + length]
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
for ins in md.disasm(code, off):
    print("%08X  %-24s %s %s" % (ins.address, ins.bytes.hex(), ins.mnemonic, ins.op_str))
