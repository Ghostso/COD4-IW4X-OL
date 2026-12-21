# -*- coding: utf-8 -*-
"""快照位级验收（2026-12-12 起替代“参考实现黄金字节”这把尺子）。

背景（血泪）：
  battle_server.py / gen_snapshot_ref.py 的 idx21（codec -94）、owned 空槽、count 三处
  与客户端真实格式不符：idx21 少了 8 位事件码字节、owned 空槽多写 12 位、count=220 却只发到 84。
  以它为 oracle 的“GOLDEN ALL OK”是假阳性；实机由此停在 clientState=9。

本脚本用**已验证解码器**（对真实 trace 173/173、snapv00 活体帧干净解出；
codec -94 语义经反汇编 0x66FB60 确认）直接解码 C# --dump-snapshot 的运行时形态：
  - 字段循环必须走到 idx=219（count=220 的高水位一致）
  - 尾部 tail=(1,5,[100,100])、clip/owned/reserve 必须解出
  - 剩余位 < 64（只允许外层 17 位 + padding + 0x05）
任一不满足 -> FAIL。

用法:
  python -X utf8 tests/check_snapshot_spec.py
"""
import os
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJ = os.path.dirname(HERE)
EXE = os.path.join(PROJ, "build", "bin", "CODOLCombatServer.exe")
DEC_DIR = r"D:\BaiduNetdiskDownload\使命召唤OL\_wf_snap_verify_20261211"
sys.path.insert(0, DEC_DIR)
import _full_dec as F  # noqa: E402


def dump(case, out_path):
    r = subprocess.run([EXE, "--dump-snapshot", out_path, case],
                       cwd=PROJ, capture_output=True, text=True)
    if r.returncode != 0 or not os.path.exists(out_path):
        raise RuntimeError("dump failed for %s: rc=%s %s %s" % (case, r.returncode, r.stdout, r.stderr))


def check(case, slot_hint):
    out = os.path.join(HERE, "spec_%s.bin" % case)
    dump(case, out)
    data = open(out, "rb").read()
    r = F.decode_full(data, 11, case)
    present = [p[0] for p in r["present"]]
    problems = []
    if r["count"] != 220:
        problems.append("count=%d (want 220)" % r["count"])
    for need in (21, 22, 23, 24, 83, 219):
        if need not in present:
            problems.append("missing idx%d" % need)
    if r["tail"][0] != 1 or r["tail"][1] != 5 or r["tail"][2] != [100, 100]:
        problems.append("tail=%r" % (r["tail"],))
    if r["clip"] is None:
        problems.append("clip=None")
    if r["owned"] is None:
        problems.append("owned=None")
    if r["reserve"] is None:
        problems.append("reserve=None")
    remaining = len(data) * 8 - r["m"].bit
    if not (1 <= remaining < 64):
        problems.append("remaining_bits=%d (want 1..63)" % remaining)
    status = "OK" if not problems else "FAIL"
    print("[%s] %-8s %dB count=%d present=%d remaining=%d  %s"
          % (status, case, len(data), r["count"], len(present), remaining,
             "" if not problems else "; ".join(problems)))
    return not problems


def main():
    if not os.path.exists(EXE):
        print("missing exe: %s" % EXE)
        return 2
    ok = True
    for case, hint in (("c1", "custom1"), ("c2", "custom2"),
                       ("c1delta", "custom1 omit"), ("c2delta", "custom2 omit")):
        try:
            ok = check(case, hint) and ok
        except Exception as e:  # noqa: BLE001
            print("[FAIL] %-8s %s" % (case, e))
            ok = False
    print("SNAPSHOT SPEC ALL OK" if ok else "SNAPSHOT SPEC FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
