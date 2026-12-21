# -*- coding: utf-8 -*-
# Disassemble an RVA range of a PE image on disk, mapping RVAs via the section table.
import sys, struct, capstone

path = sys.argv[1]
start_rva = int(sys.argv[2], 16)
end_rva = int(sys.argv[3], 16)

d = open(path, "rb").read()
pe = struct.unpack_from("<I", d, 0x3C)[0]
nsec = struct.unpack_from("<H", d, pe + 6)[0]
optsz = struct.unpack_from("<H", d, pe + 20)[0]
base = struct.unpack_from("<I", d, pe + 24 + 28)[0]
secs = []
off = pe + 24 + optsz
for k in range(nsec):
    name = d[off + k * 40: off + k * 40 + 8].rstrip(b"\0").decode("latin1")
    vs, va, rs, rp = struct.unpack_from("<IIII", d, off + k * 40 + 8)
    secs.append((name, va, vs, rp, rs))

def r2o(rva):
    for name, va, vs, rp, rs in secs:
        if va <= rva < va + max(vs, rs):
            return rp + (rva - va)
    return None

o = r2o(start_rva)
if o is None:
    print("RVA 0x%X not in any section" % start_rva)
    sys.exit(2)
end_o = r2o(end_rva - 1)
if end_o is None:
    end_o = o
code = d[o:end_o + 1]
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
n = 0
for ins in md.disasm(code, base + start_rva):
    print("%08X  %-26s %s %s" % (ins.address, ins.bytes.hex(), ins.mnemonic, ins.op_str))
    n += 1
print("-- %d instructions --" % n)
