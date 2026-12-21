# -*- coding: utf-8 -*-
"""离线验证 nt10.py::build_ncs165_tramp 生成的机器码（不注入、不启动客户端）。

从 `_KIT_SNAPFIX_20261211/nt10.py` 按源码原样抽出函数体，调用后断言：
  ① pushfd/pushad → mov eax,DATA → inc [eax]
  ② mov edx,[0x77D8240]（首 seed_in 来源）
  ③ cmp [eax],1 + jne 跳过 `mov [eax+0x20],edx`
  ④ 保存 EAX([esp+0x1C]) / EDI([esp]) 到 +0x24 / +0x28
  ⑤ popad/popfd → 被偷 5 字节 → E9 回 0x662C62
可选：capstone 可用时打印反汇编。
"""
import ast
import struct
import sys

NT10 = r"D:\BaiduNetdiskDownload\使命召唤OL\_KIT_SNAPFIX_20261211\nt10.py"
src = open(NT10, encoding="utf-8").read()
tree = ast.parse(src)
pieces = []
for node in tree.body:
    if isinstance(node, ast.FunctionDef) and node.name == "build_ncs165_tramp":
        pieces.append(ast.get_source_segment(src, node))
if not pieces:
    print("找不到 build_ncs165_tramp")
    sys.exit(2)
ns = {"struct": struct}
exec("\n\n".join(pieces), ns)
fn = ns["build_ncs165_tramp"]

CAVE = 0x18000000
DATA = 0x18015100
BACK = 0x00662C62
STOLEN = b"\xA3\x40\x82\x7D\x07"
stub = fn(CAVE, DATA, BACK, STOLEN)
print("跳板长度 %d 字节" % len(stub))
print("hex =", stub.hex())

try:
    from capstone import Cs, CS_ARCH_X86, CS_MODE_32
    md = Cs(CS_ARCH_X86, CS_MODE_32)
    print("=== 反汇编 ===")
    for i, ins in enumerate(md.disasm(stub, CAVE)):
        print("  %08X  %-20s %-8s %s" % (ins.address, ins.bytes.hex(), ins.mnemonic, ins.op_str))
        if i > 30:
            break
except Exception as e:
    print("(capstone 不可用，跳过反汇编: %r)" % (e,))

ok = True
def chk(name, cond):
    global ok
    print("  %-50s %s" % (name, "OK" if cond else "✗ 失败"))
    ok = ok and cond

chk("以 pushfd(9C)+pushad(60) 开头", stub[:2] == b"\x9C\x60")
chk("紧跟 mov eax,DATA (B8+disp32)",
    stub[2] == 0xB8 and struct.unpack("<I", stub[3:7])[0] == DATA)
chk("紧跟 inc dword [eax] (FF 00)", stub[7:9] == b"\xFF\x00")
chk("mov edx,[0x77D8240] (8B 15 + abs32)",
    b"\x8B\x15" + struct.pack("<I", 0x0077D8240) in stub)
chk("cmp dword [eax],1 (83 38 01)", b"\x83\x38\x01" in stub)
chk("mov [eax+0x20],edx (89 50 20)", b"\x89\x50\x20" in stub)
chk("mov edx,[esp+0x1C] (8B 54 24 1C) ← saved EAX", b"\x8B\x54\x24\x1C" in stub)
chk("mov [eax+0x24],edx (89 50 24)", b"\x89\x50\x24" in stub)
chk("mov edx,[esp] (8B 14 24) ← saved EDI", b"\x8B\x14\x24" in stub)
chk("mov [eax+0x28],edx (89 50 28)", b"\x89\x50\x28" in stub)
chk("含 popad(61)+popfd(9D)", b"\x61\x9D" in stub)
chk("被偷字节原样出现", STOLEN in stub)
tail = stub[-5:]
chk("以 E9 jmp rel32 收尾", tail[0] == 0xE9)
tgt = CAVE + len(stub) - 5 + 5 + struct.unpack("<i", tail[1:])[0]
chk("jmp 目标 == 0x662C62", tgt == BACK)

# jne 必须正好跳过 `mov [eax+0x20],edx`
i_cmp = stub.find(b"\x83\x38\x01")
i_jne = stub.find(b"\x75", i_cmp)
if i_cmp >= 0 and i_jne > 0:
    t_jne = CAVE + i_jne + 2 + stub[i_jne + 1]
    off = t_jne - CAVE
    chk("jne 落点 = mov edx,[esp+0x1C] (8B 54 24 1C)",
        stub[off:off + 4] == b"\x8B\x54\x24\x1C")
else:
    chk("找到 cmp+jne", False)

print("\n%s" % ("★ 全部通过" if ok else "✗ 有失败项"))
sys.exit(0 if ok else 1)
