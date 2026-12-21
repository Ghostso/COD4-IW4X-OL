# -*- coding: utf-8 -*-
"""Auto-identify engine IAT slots by narrowing candidates with the probe.

For the first unknown slot the probe reports, try candidate kernel32 exports
one at a time (written to iat_extra.txt); the candidate is accepted when that
slot no longer appears in the probe log.  Repeats until no unknown remains or
no candidate fits.

Every run executes the engine CRT inside codol_dedi.exe and is expected to
crash after logging; this is a diagnostic loop, not a server.
"""
from __future__ import annotations
import re
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
EXE = ROOT / "build" / "bin" / "codol_dedi.exe"
LOG = ROOT / "probe.log"
EXTRA = ROOT / "iat_extra.txt"
CONFIRMED = ROOT / "analysis" / "iat_confirmed.txt"

# Ordered by likelihood in MSVC CRT startup / early engine initialisation.
CANDIDATES = [
    "GetVersion", "GetVersionExA", "GetVersionExW", "GetSystemInfo", "GetNativeSystemInfo",
    "IsProcessorFeaturePresent", "GetModuleHandleA", "GetModuleHandleW",
    "GetModuleFileNameA", "GetModuleFileNameW",
    "GetEnvironmentStringsW", "FreeEnvironmentStringsW",
    "WideCharToMultiByte", "MultiByteToWideChar", "SetHandleCount",
    "GetFileType", "SetStdHandle", "GetStdHandle", "WriteFile", "ReadFile",
    "CloseHandle", "GetLastError", "SetLastError", "IsDebuggerPresent",
    "UnhandledExceptionFilter", "SetUnhandledExceptionFilter",
    "GetCurrentProcess", "DuplicateHandle", "VirtualAlloc", "VirtualFree",
    "VirtualQuery", "Sleep", "TlsAlloc", "TlsFree", "TlsGetValue", "TlsSetValue",
    "CreateFileA", "CreateFileW", "GetFileSize", "SetFilePointer",
    "GetConsoleMode", "SetConsoleMode", "GetConsoleOutputCP", "SetConsoleCtrlHandler",
    "LoadLibraryA", "FreeLibrary", "GetProcessHeap", "HeapAlloc", "HeapFree",
    "HeapSize", "HeapReAlloc", "GetSystemTime", "GetLocalTime",
    "GetTickCount64", "GetSystemTimeAsFileTime", "GetProcessTimes",
    "SetUnhandledExceptionFilter", "GetCommandLineW", "GetEnvironmentVariableA",
    "GetEnvironmentVariableW", "SetEnvironmentVariableA", "SetEnvironmentVariableW",
    "GetFullPathNameA", "GetFullPathNameW", "GetCurrentDirectoryA", "GetCurrentDirectoryW",
    "SetCurrentDirectoryA", "SetCurrentDirectoryW", "FindFirstFileA", "FindNextFileA",
    "FindClose", "GetFileAttributesA", "CreateDirectoryA", "DeleteFileA",
    "MoveFileA", "GetTempPathA", "GetTempFileNameA",
]


def run_probe() -> tuple[int, list[str]]:
    if LOG.exists():
        try:
            LOG.unlink()
        except OSError:
            pass
    try:
        p = subprocess.run([str(EXE), "--probe"], cwd=str(ROOT),
                           capture_output=True, timeout=20)
        rc = p.returncode
    except subprocess.TimeoutExpired:
        rc = -999
    slots = []
    if LOG.exists():
        for line in LOG.read_text(encoding="utf-8", errors="replace").splitlines():
            m = re.search(r"\[slot (0x[0-9A-Fa-f]+)\]", line)
            if m:
                slots.append(m.group(1).upper().replace("0X", "0x"))
    return rc, slots


def write_extra(rows: list[tuple[str, str]]) -> None:
    EXTRA.write_text("".join("%s %s\n" % (a, b) for a, b in rows), encoding="utf-8")


def main() -> int:
    CONFIRMED.parent.mkdir(parents=True, exist_ok=True)
    confirmed: list[tuple[str, str]] = []
    if CONFIRMED.exists():
        for line in CONFIRMED.read_text(encoding="utf-8").splitlines():
            parts = line.split()
            if len(parts) == 2:
                confirmed.append((parts[0], parts[1]))

    for round_no in range(1, 201):
        write_extra(confirmed)
        rc, slots = run_probe()
        if not slots:
            print("[auto] round %d: no unknown slot logged (rc=%d)" % (round_no, rc))
            break
        slot = slots[0]
        if any(s == slot for s, _ in confirmed):
            print("[auto] %s already confirmed but still hit -> wrong binding, stop" % slot)
            break
        print("[auto] round %d: first unknown %s (log %d slots)" % (round_no, slot, len(slots)))
        accepted = None
        for cand in CANDIDATES:
            if any(s == slot and n == cand for s, n in confirmed):
                continue
            trial = confirmed + [(slot, cand)]
            write_extra(trial)
            rc2, slots2 = run_probe()
            if slot not in slots2:
                accepted = cand
                print("[auto]   %s <- %s  (rc=%d, slots now %d)" % (slot, cand, rc2, len(slots2)))
                break
        if not accepted:
            print("[auto]   no candidate matched; stop")
            break
        confirmed.append((slot, accepted))
        CONFIRMED.write_text("".join("%s %s\n" % (a, b) for a, b in confirmed), encoding="utf-8")

    write_extra(confirmed)
    print("[auto] confirmed %d slots -> %s" % (len(confirmed), CONFIRMED))
    return 0


if __name__ == "__main__":
    sys.exit(main())
