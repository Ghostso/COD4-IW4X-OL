# -*- coding: utf-8 -*-
# Audit engine call sites dispatching through the fake D3D device/factory
# globals, with simple register taint tracking:
#   obj   : reg loaded from [global]
#   vtbl  : reg loaded from [obj+0]
#   meth  : reg loaded from [vtbl+disp]
# Prints the vtable index and number of pushes since the previous call.
import struct, sys, capstone

path = sys.argv[1]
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

md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.detail = True
moffs_forms = {0x05, 0x0d, 0x15, 0x1d, 0x25, 0x2d, 0x35, 0x3d}

def insn_start(occ):
    if d[occ - 1] == 0xA1:
        return occ - 1
    if d[occ - 2] == 0x8B and d[occ - 1] in moffs_forms:
        return occ - 2
    return None

for gva, gname in ((0x011C0E88, "factory"), (0x011C0E8C, "device")):
    pat = struct.pack("<I", gva)
    i = 0
    while True:
        j = d.find(pat, i)
        if j < 0:
            break
        i = j + 1
        if j < 2:
            continue
        st = insn_start(j)
        if st is None:
            continue
        va = base + st
        obj = set()
        vtbl = set()
        meth = {}             # reg -> index
        pushes = 0
        for ins in md.disasm(d[st:st + 900], va):
            m, ops = ins.mnemonic, ins.operands
            handled = False
            if m == "push":
                pushes += 1
                if ops and ops[0].type == capstone.x86.X86_OP_REG:
                    pass
                continue
            if m == "call":
                target = None
                if ops and ops[0].type == capstone.x86.X86_OP_MEM:
                    b = ins.reg_name(ops[0].mem.base)
                    if b in vtbl:
                        target = ("vtbl", ops[0].mem.disp // 4)
                    elif b in obj:
                        target = ("obj-slots", ops[0].mem.disp // 4)
                elif ops and ops[0].type == capstone.x86.X86_OP_REG:
                    r = ins.reg_name(ops[0].reg)
                    if r in meth:
                        target = ("vtbl", meth[r])
                if target:
                    print("%08X  %-7s idx=%-4d pushes_since_prev_call=%d  (%s)" %
                          (ins.address, gname, target[1], pushes, target[0]))
                    pushes = 0
                    obj = set()
                    vtbl = set()
                    meth = {}
                else:
                    # non-vtable call: caller-saved regs die, callee-saved survive
                    for rn in ("eax", "ecx", "edx"):
                        obj.discard(rn); vtbl.discard(rn); meth.pop(rn, None)
                continue
            if m in ("ret", "jmp", "ljmp"):
                break
            if m in ("add", "sub") and len(ops) == 2 and ops[0].type == capstone.x86.X86_OP_REG \
                    and ins.reg_name(ops[0].reg) == "esp" and ops[1].type == capstone.x86.X86_OP_IMM:
                dv = ops[1].imm
                pushes += (-dv // 4) if m == "add" else (dv // 4)
                continue
            if m == "mov" and len(ops) == 2:
                dst, src = ops
                if dst.type == capstone.x86.X86_OP_REG:
                    dr = ins.reg_name(dst.reg)
                    if src.type == capstone.x86.X86_OP_MEM:
                        sb = ins.reg_name(src.mem.base) if src.mem.base else None
                        disp = src.mem.disp
                        if sb in obj and disp == 0:
                            vtbl.add(dr)
                        elif sb in vtbl and disp != 0:
                            meth[dr] = disp // 4
                        elif src.mem.base == 0 and src.mem.index == 0 and disp == gva:
                            obj.add(dr)
                        else:
                            obj.discard(dr); vtbl.discard(dr); meth.pop(dr, None)
                    else:
                        obj.discard(dr); vtbl.discard(dr); meth.pop(dr, None)
                continue
            # any other insn that writes a register: clear its taint
            if ins.regs_access()[1]:
                for r in ins.regs_access()[1]:
                    rn = ins.reg_name(r)
                    obj.discard(rn); vtbl.discard(rn); meth.pop(rn, None)
        # end for
print("done")
