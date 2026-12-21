# -*- coding: utf-8 -*-
"""Regenerate tools/cases.txt (600 usercmd decoder conformance cases).

The corpus is produced by the frozen reference encoder
(CODOL_SERVER_319_20261021/tools/gen_cases.py, deterministic seed 0x51ED and
self-validated against ref_reader before writing).  This wrapper only locates
that package and runs it with the desired output path.

Usage: python -X utf8 tools/gen_user_cases.py [out.txt]
       CODOL_REF_DIR=<package root> overrides the default location.
"""
import os
import subprocess
import sys

REF = os.environ.get(
    "CODOL_REF_DIR",
    r"D:\BaiduNetdiskDownload\使命召唤OL\CODOL_SERVER_319_20261021")
TOOLS = os.path.join(REF, "tools")
GEN = os.path.join(TOOLS, "gen_cases.py")
OUT = (sys.argv[1] if len(sys.argv) > 1 else
       os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                    "tools", "cases.txt"))

if not os.path.isfile(GEN):
    raise SystemExit("reference generator not found: %s" % GEN)

r = subprocess.run([sys.executable, "-X", "utf8", GEN, OUT], cwd=TOOLS)
if r.returncode != 0:
    raise SystemExit("reference generator failed (%d)" % r.returncode)
print("cases written to %s" % OUT)
