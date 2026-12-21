# -*- coding: utf-8 -*-
"""Same-session IAT resolver for the CODOL client.

Attaches read-only to a running codoMP_client_shipRetail.exe and resolves the
engine's IAT block (VA 0xCA8000..0xCA8764) to (module, export) pairs:

    slot -> private trampoline (E9)
         -> Base.dll stub (E9)
         -> .tvm0 decoder (A1 <global>; 35 <key>; jmp eax)
         -> relay = *(global) ^ key
         -> module export (or one more pointer hop)

Writes <out>\\iat_session.json plus raw blobs:
    iat_block.bin   the 473 dwords at 0xCA8000
    modules.json    module list with bases/sizes/paths

Read-only: OpenProcess(PROCESS_VM_READ|PROCESS_QUERY_INFORMATION), no writes.
Run it in the same session as the client, ideally right after unpack.
"""
from __future__ import annotations
import argparse
import ctypes
import ctypes.wintypes as wt
import json
import struct
import sys
import time
from pathlib import Path

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
k32.OpenProcess.restype = wt.HANDLE
k32.ReadProcessMemory.restype = wt.BOOL
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.CreateToolhelp32Snapshot.restype = wt.HANDLE
k32.CloseHandle.argtypes = [wt.HANDLE]

IAT_BEGIN = 0x00CA8000
IAT_END = 0x00CA8764


class MODULEENTRY32W(ctypes.Structure):
    _fields_ = [("dwSize", wt.DWORD), ("th32ModuleID", wt.DWORD), ("th32ProcessID", wt.DWORD),
                ("GlblcntUsage", wt.DWORD), ("ProccntUsage", wt.DWORD),
                ("modBaseAddr", ctypes.c_void_p), ("modBaseSize", wt.DWORD),
                ("hModule", wt.HMODULE), ("szModule", ctypes.c_wchar * 256),
                ("szExePath", ctypes.c_wchar * 260)]


def modules(pid):
    snap = k32.CreateToolhelp32Snapshot(0x08 | 0x10, pid)
    if not snap or snap in (-1, 0xFFFFFFFF, 0xFFFFFFFFFFFFFFFF):
        return []
    me = MODULEENTRY32W(); me.dwSize = ctypes.sizeof(me); rows = []
    try:
        if k32.Module32FirstW(snap, ctypes.byref(me)):
            while True:
                rows.append({"name": me.szModule, "base": int(me.modBaseAddr or 0),
                             "size": int(me.modBaseSize), "path": me.szExePath})
                if not k32.Module32NextW(snap, ctypes.byref(me)):
                    break
    finally:
        k32.CloseHandle(snap)
    return rows


def read(proc, addr, size):
    buf = ctypes.create_string_buffer(size)
    got = ctypes.c_size_t()
    if k32.ReadProcessMemory(proc, ctypes.c_void_p(addr), buf, size, ctypes.byref(got)):
        return buf.raw[:got.value]
    return b""


def u32(b, off=0):
    return struct.unpack_from("<I", b, off)[0]


def i32(b, off=0):
    return struct.unpack_from("<i", b, off)[0]


def find_module(mods, addr):
    for m in mods:
        if m["base"] <= addr < m["base"] + m["size"]:
            return m
    return None


def export_name(mods, addr):
    m = find_module(mods, addr)
    if not m:
        return None, None
    rva = addr - m["base"]
    d = Path(m["path"]).read_bytes() if m["path"] and Path(m["path"]).is_file() else None
    if not d:
        return m["name"], None
    pe = u32(d, 0x3C)
    nsec = struct.unpack_from("<H", d, pe + 6)[0]
    opt = pe + 24
    st = opt + struct.unpack_from("<H", d, pe + 20)[0]
    secs = []
    for i in range(nsec):
        o = st + i * 40
        vs, va, rs, rp = struct.unpack_from("<IIII", d, o + 8)
        secs.append((va, vs, rs, rp))

    def r2o(r):
        for va, vs, rs, rp in secs:
            if va <= r < va + max(vs, rs):
                return rp + (r - va)
        return None

    exp_rva, exp_size = struct.unpack_from("<II", d, opt + 96)
    if not exp_rva:
        return m["name"], None
    o = r2o(exp_rva)
    if o is None:
        return m["name"], None
    vals = struct.unpack_from("<IIHHIIIIIII", d, o)
    namerva, nnames, addrf, addrn, addro = vals[4], vals[6], vals[8], vals[9], vals[10]
    nt = r2o(namerva)
    af = r2o(addrf)
    ao = r2o(addro)
    if nt is None or af is None or ao is None:
        return m["name"], None
    best = None
    for i in range(nnames):
        srva = u32(d, nt + i * 4)
        so = r2o(srva)
        if so is None:
            continue
        end = d.find(b"\0", so)
        name = d[so:end].decode("latin1", errors="replace")
        ordi = struct.unpack_from("<H", d, ao + i * 2)[0]
        frva = u32(d, af + ordi * 4)
        if frva == rva:
            return m["name"], name
        if best is None and abs((frva & 0xFFFF) - (rva & 0xFFFF)) < 0x40 and (frva >> 16) == (rva >> 16):
            best = name
    return m["name"], best


def decode_hop(proc, addr, mods, depth=0, trail=None):
    """Follow E9/FF25 and the .tvm0 decoder. Returns (final_addr, trail)."""
    if trail is None:
        trail = []
    if depth > 6 or not addr:
        return addr, trail
    b = read(proc, addr, 16)
    if len(b) < 6:
        return addr, trail
    if b[0] == 0xE9:
        tgt = addr + 5 + i32(b, 1)
        trail.append(["E9", addr, tgt])
        return decode_hop(proc, tgt, mods, depth + 1, trail)
    if b[0] == 0xFF and b[1] == 0x25:
        p = u32(b, 2)
        tgt = u32(read(proc, p, 4))
        trail.append(["FF25", addr, p, tgt])
        return decode_hop(proc, tgt, mods, depth + 1, trail)
    if b[0] == 0xA1:
        g = u32(b, 1)
        # A1 <global> 35 <key> ...  (xor eax, imm32)
        if b[5] == 0x35:
            key = u32(b, 6)
            raw = u32(read(proc, g, 4))
            relay = raw ^ key
            trail.append(["TVM0", addr, g, key, raw, relay])
            return decode_hop(proc, relay, mods, depth + 1, trail)
        raw = u32(read(proc, g, 4))
        trail.append(["A1", addr, g, raw])
        return decode_hop(proc, raw, mods, depth + 1, trail)
    if b[0] == 0xB8:
        imm = u32(b, 1)
        trail.append(["B8", addr, imm])
        return decode_hop(proc, imm, mods, depth + 1, trail)
    return addr, trail


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--pid", type=int, default=0)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--wait", type=int, default=0, help="seconds to wait for the client")
    ap.add_argument("--delay", type=int, default=8, help="seconds after the client appears")
    ap.add_argument("--retries", type=int, default=5, help="re-read attempts")
    a = ap.parse_args()

    pid = a.pid
    if not pid:
        import subprocess
        deadline = time.time() + max(a.wait, 0)
        while True:
            out = subprocess.run(["tasklist", "/FI", "IMAGENAME eq codoMP_client_shipRetail.exe",
                                  "/FO", "CSV", "/NH"], capture_output=True, text=True,
                                 errors="replace").stdout
            for line in out.splitlines():
                cols = [x.strip('"') for x in line.split('","')]
                if cols and cols[0].lower() == "codomp_client_shipretail.exe":
                    try:
                        pid = int(cols[1].replace(",", ""))
                    except ValueError:
                        pass
            if pid or time.time() >= deadline:
                break
            time.sleep(0.5)
    if not pid:
        print("no client pid")
        return 2

    time.sleep(max(a.delay, 0))
    last = None
    for attempt in range(max(a.retries, 1)):
        proc = k32.OpenProcess(0x0010 | 0x0400, False, pid)  # VM_READ | QUERY_INFORMATION
        if not proc:
            print("OpenProcess failed: %lu" % ctypes.get_last_error())
            time.sleep(3)
            continue
        mods = modules(pid)
        a.out.mkdir(parents=True, exist_ok=True)
        (a.out / "modules.json").write_text(json.dumps(mods, indent=2), encoding="utf-8")
        count = (IAT_END - IAT_BEGIN) // 4
        block = read(proc, IAT_BEGIN, count * 4)
        if len(block) >= count * 4:
            (a.out / "iat_block.bin").write_bytes(block)
            rows = []
            for i in range(count):
                v = u32(block, i * 4)
                va = IAT_BEGIN + i * 4
                if not v:
                    rows.append({"slot": hex(va), "value": 0, "status": "zero"})
                    continue
                m = find_module(mods, v)
                if m:
                    dll, name = export_name(mods, v)
                    rows.append({"slot": hex(va), "value": hex(v), "status": "direct_module",
                                 "dll": dll, "api": name})
                    continue
                final, trail = decode_hop(proc, v, mods)
                dll, name = export_name(mods, final)
                status = "resolved" if name else ("module_unresolved" if dll else "unresolved")
                rows.append({"slot": hex(va), "value": hex(v), "status": status,
                             "dll": dll, "api": name, "final": hex(final), "trail": trail})
            (a.out / "iat_session.json").write_text(json.dumps(rows, indent=2), encoding="utf-8")
            resolved = sum(1 for r in rows if r.get("api"))
            print("attempt %d: slots=%d resolved=%d -> %s"
                  % (attempt, len(rows), resolved, a.out / "iat_session.json"))
            k32.CloseHandle(proc)
            if last is None or resolved > last:
                last = resolved
            if resolved >= 20:
                return 0
        else:
            print("attempt %d: short read (%d bytes)" % (attempt, len(block)))
            k32.CloseHandle(proc)
            if last is None:
                last = 0
        time.sleep(4)
    print("final resolved=%s" % last)
    return 0 if (last or 0) > 0 else 4


if __name__ == "__main__":
    sys.exit(main())
