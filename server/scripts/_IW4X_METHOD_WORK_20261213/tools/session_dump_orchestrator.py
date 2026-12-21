# -*- coding: utf-8 -*-
"""Orchestrate one frozen-chain run plus a same-session IAT dump.

Prerequisite: the elevated agent is running (run_elevated_agent_admin_fixed.cmd,
UAC prompt).  The agent is a ThreadingTCPServer, so the dump request and the
chain's run_all.py request can coexist.

Sequence:
  1. verify the agent (json + pid alive)
  2. run_frozen_chain_once.py --verify-only / --authorize-next-launch
  3. start the dumper via the agent (waits for the client, then resolves the IAT)
  4. start the frozen chain (--no-battle, long enough for lobby + client)
  5. report both results
"""
from __future__ import annotations
import argparse
import json
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(r"D:\BaiduNetdiskDownload\使命召唤OL")
CHAIN = ROOT / "run_codol_001" / "run_frozen_chain_once.py"
AGENT = ROOT / "CODOLServer" / "logs" / "elevated_agent.json"
DUMPER = ROOT / "CODOL_DEDICATED_319_20261130" / "tools" / "dump_iat_session.py"
GAME = ROOT / "COD OL"


def agent_call(payload: dict, timeout: int) -> dict:
    with socket.create_connection(("127.0.0.1", int(payload["port"])), timeout=timeout) as s:
        s.sendall((json.dumps(payload["req"]) + "\n").encode("utf-8"))
        buf = b""
        while not buf.endswith(b"\n"):
            chunk = s.recv(65536)
            if not chunk:
                break
            buf += chunk
    return json.loads(buf.decode("utf-8", "replace"))


def agent_alive() -> tuple[bool, dict]:
    if not AGENT.is_file():
        return False, {}
    st = json.loads(AGENT.read_text(encoding="utf-8"))
    out = subprocess.run(["tasklist", "/FI", "PID eq %d" % int(st["pid"]), "/FO", "CSV", "/NH"],
                         capture_output=True, text=True, errors="replace").stdout
    return str(st["pid"]) in out, st


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=300)
    ap.add_argument("--out", type=Path,
                    default=ROOT / "CODOL_DEDICATED_319_20261130" / "analysis" / "session_dump")
    a = ap.parse_args()

    ok, st = agent_alive()
    if not ok:
        print("elevated agent is NOT running.")
        print("start it first (UAC prompt):")
        print(r"  D:\BaiduNetdiskDownload\使命召唤OL\run_codol_001\run_elevated_agent_admin_fixed.cmd")
        return 2

    chk = subprocess.run([sys.executable, "-X", "utf8", str(CHAIN), "--verify-only"],
                         capture_output=True, text=True, errors="replace")
    print(chk.stdout.strip() or chk.stderr.strip())
    if chk.returncode != 0:
        return chk.returncode
    subprocess.run([sys.executable, "-X", "utf8", str(CHAIN), "--authorize-next-launch"],
                   capture_output=True, text=True, errors="replace")

    a.out.mkdir(parents=True, exist_ok=True)
    dump_req = {
        "port": st["port"],
        "req": {"token": st["token"], "action": "run",
                "argv": [sys.executable, "-I", str(DUMPER), "--out", str(a.out),
                         "--wait", str(a.seconds), "--delay", "12", "--retries", "12"],
                "cwd": str(ROOT), "timeout": a.seconds + 600},
    }
    dump_result = {}

    def dump_worker():
        try:
            dump_result["resp"] = agent_call(dump_req, a.seconds + 660)
        except Exception as exc:  # noqa: BLE001
            dump_result["error"] = repr(exc)

    t = threading.Thread(target=dump_worker, daemon=True)
    t.start()
    print("[orch] dumper started via agent; launching frozen chain ...", flush=True)

    chain = subprocess.run([sys.executable, "-X", "utf8", str(CHAIN),
                            "--game-root", str(GAME), "--seconds", str(a.seconds),
                            "--no-battle"],
                           capture_output=True, text=True, errors="replace")
    print(chain.stdout[-4000:] if chain.stdout else "")
    if chain.stderr:
        print("chain stderr:", chain.stderr[-2000:])

    t.join(timeout=a.seconds + 660)
    if "resp" in dump_result:
        resp = dump_result["resp"]
        print("[orch] dump ok=%s rc=%s" % (resp.get("ok"), resp.get("rc")))
        if resp.get("stdout"):
            print(resp["stdout"][-4000:])
        if resp.get("stderr"):
            print("dump stderr:", resp["stderr"][-2000:])
    else:
        print("[orch] dump error:", dump_result.get("error"))
    print("[orch] chain rc=%s, dump dir=%s" % (chain.returncode, a.out))
    return chain.returncode


if __name__ == "__main__":
    sys.exit(main())
