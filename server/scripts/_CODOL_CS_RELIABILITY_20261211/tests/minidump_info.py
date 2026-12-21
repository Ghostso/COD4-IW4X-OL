# 读取 Windows minidump：异常记录 + 模块表（把异常地址映射到模块）。
# 用法: python -I -X utf8 minidump_info.py <dump.dmp>
import struct, sys, os

p = sys.argv[1]
d = open(p, 'rb').read()
if d[:4] != b'MDMP':
    raise SystemExit('not a minidump')
(nstreams, dir_rva) = struct.unpack_from('<II', d, 8)
print('streams=%d dir=0x%x size=%d' % (nstreams, dir_rva, len(d)))

streams = {}
for i in range(nstreams):
    t, sz, rva = struct.unpack_from('<III', d, dir_rva + i * 12)
    streams[t] = (sz, rva)

def ustr(rva):
    ln = struct.unpack_from('<I', d, rva)[0]
    return d[rva + 4:rva + 4 + ln].decode('utf-16le', 'replace')

# ModuleList = 4
mods = []
if 4 in streams:
    sz, rva = streams[4]
    n = struct.unpack_from('<I', d, rva)[0]
    off = rva + 4
    for i in range(n):
        base, size, cksum, tds, namerva = struct.unpack_from('<QIIII', d, off)
        name = ustr(namerva)
        mods.append((base, size, name))
        off += 108

def where(addr):
    for base, size, name in mods:
        if base <= addr < base + size:
            return '%s+0x%x (base=0x%x)' % (name, addr - base, base)
    return '0x%x (未在模块表中)' % addr

# ExceptionStream = 6
exc_tid = None
if 6 in streams:
    sz, rva = streams[6]
    tid = struct.unpack_from('<I', d, rva)[0]
    exc_tid = tid
    code, flags, rec, addr, nparams = struct.unpack_from('<IIQQI', d, rva + 8)
    params = struct.unpack_from('<15Q', d, rva + 8 + 32)
    print('exception thread=0x%x code=0x%08X flags=0x%x address=0x%x params=%d' % (tid, code, flags, addr, nparams))
    print('  fault address -> ' + where(addr))
    print('  info: ' + ', '.join('0x%x' % x for x in params[:nparams]))
else:
    print('no exception stream')

# ThreadList = 3：异常线程的 x86 CONTEXT 寄存器
if 3 in streams and exc_tid is not None:
    sz, rva = streams[3]
    n = struct.unpack_from('<I', d, rva)[0]
    off = rva + 4
    for i in range(n):
        tid = struct.unpack_from('<I', d, off)[0]
        ctx_size, ctx_rva = struct.unpack_from('<II', d, off + 40)
        if tid == exc_tid and ctx_rva and ctx_size >= 0xCC:
            regs = struct.unpack_from('<6I', d, ctx_rva + 0x9C)   # Edi Esi Ebx Edx Ecx Eax
            ebp, eip, _, _, esp, _ = struct.unpack_from('<6I', d, ctx_rva + 0xB4)
            print('  context: EDI=0x%x ESI=0x%x EBX=0x%x EDX=0x%x ECX=0x%x EAX=0x%x EBP=0x%x EIP=0x%x ESP=0x%x'
                  % (regs[0], regs[1], regs[2], regs[3], regs[4], regs[5], ebp, eip, esp))
            # 该线程的栈内存：扫描落在模块内的一级返回地址（粗略调用链）
            st_lo, st_hi = struct.unpack_from('<QQ', d, off + 24)
            st_size, st_rva = struct.unpack_from('<II', d, off + 32)
            if st_size > 0:
                stack = d[st_rva:st_rva + st_size]
                print('  stack: va=0x%x..0x%x size=%d' % (st_lo, st_hi, st_size))
                seen = []
                for j in range(0, len(stack) - 3, 4):
                    v = struct.unpack_from('<I', stack, j)[0]
                    loc = where(v)
                    if '未在模块表中' not in loc:
                        if not seen or seen[-1][0] != v:
                            seen.append((v, loc))
                for v, loc in seen[:80]:
                    print('    [esp+0x%x] 0x%x -> %s' % (0, v, loc))
            break
        off += 48

print('modules=%d' % len(mods))
for base, size, name in sorted(mods):
    if 'nvldumd' in name.lower() or 'codomp' in name.lower() or 'd3d' in name.lower():
        print('  %-70s base=0x%x size=0x%x' % (name, base, size))
