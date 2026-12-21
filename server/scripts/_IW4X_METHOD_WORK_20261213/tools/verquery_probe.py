# -*- coding: utf-8 -*-
"""Offline reproduction of 0x642500's version-query logic.

Disassembly of RVA 0x642500 (from engine_319_clean.bin):

  0x642533  lea esi,[ebp-0x108]
  0x642539  call 0x7771B0              ; fills the 0x104-byte path buffer
  0x64253E  push 0
  0x642540  mov ecx,esi
  0x642542  push ecx
  0x642543  call [0xCA84B8]            ; GetFileVersionInfoSizeA(path, &handle)
  0x642549  mov esi,eax                ; esi = size
  0x64254B  lea ebx,[esi+2]            ; ebx = size + 2
  0x64254E  push ebx
  0x64254F  call 0xC3BF58              ; operator new[](size+2)
  0x642557  mov edi,eax
  ...
  0x642563  push edi ; push esi ; push 0 ; lea edx,[ebp-0x108] ; push edx
  0x642579  call [0xCA84B4]            ; GetFileVersionInfoA(path, 0, size, buf)
  0x64257F  lea eax,[ebp-0x114] ; push eax
  0x642586  lea ecx,[ebp-0x10c] ; push ecx
  0x64258D  push 0xDC7120              ; "\\"
  0x642592  push edi                   ; buf
  0x642593  call [0xCA84BC]            ; VerQueryValueA(buf, "\\", &p, &len)
  0x642599  mov ecx,[ebp-0x10C]        ; <-- FAULTED: ecx = 0
  0x64259F  mov eax,[ecx+8]            ; access violation

So the crash needs VerQueryValueA to return TRUE while leaving [ebp-0x10C] at 0.
This script drives the real version.dll APIs to find out whether that is
possible with a normal (non-NULL) file version block.
"""
import ctypes
import ctypes.wintypes as wt
import sys

ver = ctypes.WinDLL("version")
ver.GetFileVersionInfoSizeA.argtypes = [wt.LPCSTR, ctypes.POINTER(wt.DWORD)]
ver.GetFileVersionInfoSizeA.restype = wt.DWORD
ver.GetFileVersionInfoA.argtypes = [wt.LPCSTR, wt.DWORD, wt.DWORD, wt.LPVOID]
ver.GetFileVersionInfoA.restype = wt.BOOL
ver.VerQueryValueA.argtypes = [wt.LPVOID, wt.LPCSTR, ctypes.POINTER(wt.LPVOID), ctypes.POINTER(wt.UINT)]
ver.VerQueryValueA.restype = wt.BOOL


def query(path, sub):
    handle = wt.DWORD(0)
    size = ver.GetFileVersionInfoSizeA(path.encode(), ctypes.byref(handle))
    if size == 0:
        return ("NO_SIZE", ctypes.get_last_error(), 0, None, None)
    buf = ctypes.create_string_buffer(size)
    ok = ver.GetFileVersionInfoA(path.encode(), 0, size, buf)
    ptr = ctypes.c_void_p(0)
    ln = wt.UINT(0)
    okq = ver.VerQueryValueA(buf, sub.encode(), ctypes.byref(ptr), ctypes.byref(ln))
    return ("size=%d getinfo=%d query=%d ptr=%s len=%d" % (size, ok, okq, hex(ptr.value or 0), ln.value),)


for sub in ("\\", "\\StringFileInfo"):
    print(sub, query(r"C:\Windows\System32\kernel32.dll", sub))

# The interesting case: what does VerQueryValueA do when it is handed a buffer
# that does NOT contain a version resource?  GetFileVersionInfoA would have
# failed, but the engine ignores its return value.
bad = ctypes.create_string_buffer(b"\x00" * 64)
ptr = ctypes.c_void_p(0xDEADBEEF)
ln = wt.UINT(7)
okq = ver.VerQueryValueA(bad, b"\\", ctypes.byref(ptr), ctypes.byref(ln))
print("garbage buffer: query=%d ptr=%s len=%d" % (okq, hex(ptr.value or 0), ln.value))
