import ctypes
import ctypes.wintypes as wt
import sys

path = sys.argv[1]
offset = int(sys.argv[2], 0)
length = int(sys.argv[3], 0)

k32 = ctypes.WinDLL('kernel32', use_last_error=True)

GENERIC_READ = 0x80000000
OPEN_EXISTING = 3
FILE_FLAG_OVERLAPPED = 0x40000000
INVALID_HANDLE_VALUE = ctypes.c_void_p(-1).value

class OVERLAPPED(ctypes.Structure):
    _fields_ = [("Internal", ctypes.c_void_p),
                ("InternalHigh", ctypes.c_void_p),
                ("Offset", wt.DWORD),
                ("OffsetHigh", wt.DWORD),
                ("hEvent", wt.HANDLE)]

k32.CreateFileW.restype = wt.HANDLE
k32.CreateFileW.argtypes = [wt.LPCWSTR, wt.DWORD, wt.DWORD, ctypes.c_void_p,
                            wt.DWORD, wt.DWORD, wt.HANDLE]
k32.ReadFile.argtypes = [wt.HANDLE, ctypes.c_void_p, wt.DWORD,
                         ctypes.POINTER(wt.DWORD), ctypes.POINTER(OVERLAPPED)]
k32.GetOverlappedResult.argtypes = [wt.HANDLE, ctypes.POINTER(OVERLAPPED),
                                    ctypes.POINTER(wt.DWORD), wt.BOOL]

h = k32.CreateFileW(path, GENERIC_READ, 1, None, OPEN_EXISTING,
                    FILE_FLAG_OVERLAPPED, None)
print("handle", hex(h & 0xFFFFFFFFFFFFFFFF) if h else "FAIL", "err", ctypes.get_last_error())
if h == INVALID_HANDLE_VALUE or not h:
    sys.exit(1)

buf = ctypes.create_string_buffer(length)
ovl = OVERLAPPED()
ovl.Offset = offset & 0xFFFFFFFF
ovl.OffsetHigh = (offset >> 32) & 0xFFFFFFFF
n = wt.DWORD(0)
ok = k32.ReadFile(h, buf, length, ctypes.byref(n), ctypes.byref(ovl))
print("ReadFile ok", ok, "err", ctypes.get_last_error(), "immediate", n.value)

# poll up to 5s
import time
for i in range(50):
    got = wt.DWORD(0)
    r = k32.GetOverlappedResult(h, ctypes.byref(ovl), ctypes.byref(got), False)
    err = ctypes.get_last_error()
    if r:
        print("completed after %.1fs bytes=%d" % (i * 0.1, got.value))
        break
    if err != 996:
        print("GetOverlappedResult failed err", err)
        break
    time.sleep(0.1)
else:
    print("STILL PENDING after 5s (Internal=%#x InternalHigh=%#x)"
          % (ovl.Internal or 0, ovl.InternalHigh or 0))
