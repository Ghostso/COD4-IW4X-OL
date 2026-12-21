import sys,struct,capstone
path=sys.argv[1]; a=int(sys.argv[2],16); b=int(sys.argv[3],16)
d=open(path,"rb").read()
md=capstone.Cs(capstone.CS_ARCH_X86,capstone.CS_MODE_32)
base=0x400000
def safe(s):
    return s.encode("ascii","replace").decode("ascii")
print("range VA 0x%X-0x%X"%(base+a,base+b))
for ins in md.disasm(d[a:b],base+a):
    m=ins.mnemonic; o=ins.op_str
    if m in ("call","jmp") and o.startswith("0x"):
        print("  %08X %-8s %s"%(ins.address,m,o))
    elif m=="push" and o.startswith("0x"):
        v=int(o,16)
        if 0xD00000<=v<0xE60000 or 0x1C00000<=v<0x3400000 or 0x7600000<=v<0x8800000:
            fo=v-base; s=d[fo:fo+40].split(b"\x00")[0]
            print("  %08X push     0x%X  ; %r"%(ins.address,v,safe(s.decode("latin1"))))
    elif m in ("mov","cmp","test"):
        if any(g in o for g in ("0x82C3","0x1C1D1","0x77E7","0xC734","0x3143","0x32A","0x7577b","0x7577B")):
            print("  %08X %-8s %s"%(ins.address,m,o))
