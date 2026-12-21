# -*- coding: utf-8 -*-
"""Extract the embedded .ff fastfile from a CODOL IIPS .ifs container.

Read-only on the retail client; writes only to build\\iips_cache\\.

Container facts (verified on this install):
  - magic 'nifs' at offset 0, header layout seen in IIPSFilelist.ini installs
  - the embedded fastfile starts at the first b'IWff0100' (offset varies: 362/366/342)
  - the payload is followed by another b'IWff0100' block (patch/tail)
So the first fastfile spans [first_magic, next_magic).

Usage:
  python -X utf8 tools/extract_ifs_ff.py <ifs-or-dir> [outdir] [--verify-main]
Verify mode compares extracted bytes with COD OL\\main\\<name>.ff when present.
"""
import os
import re
import sys

MAGIC = b"IWff0100"
DEFAULT_DIR = r"D:\BaiduNetdiskDownload\使命召唤OL\COD OL\IIPS\IIPSDownload"
MAIN_DIR = r"D:\BaiduNetdiskDownload\使命召唤OL\COD OL\main"
OUT_DIR = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                       "build", "iips_cache")

# ff_init_mp_afghan_V17.ifs -> mp_afghan
# ff_dlc19_mp_clash_killhouse_sh_V34.ifs -> mp_clash_killhouse_sh
# ff_init_zm_asylum_V70.ifs -> zm_asylum
TOKEN_RE = re.compile(r"^(?:ff|lf)(?:_hi)?_(?:init_|dlc\d+_)?(.+?)_V\d+(?:\.\d+)?\.ifs$")


def token_of(name):
    m = TOKEN_RE.match(name)
    return m.group(1) if m else None


def extract(path):
    d = open(path, "rb").read()
    if d[:4] != b"nifs":
        return None, "not nifs"
    first = d.find(MAGIC)
    if first < 0:
        return None, "no IWff"
    nxt = d.find(MAGIC, first + len(MAGIC))
    if nxt < 0:
        # Some containers hold a single fastfile that runs to EOF (no trailing
        # patch block).  The engine reads by block offsets, so trailing bytes
        # after the fastfile are harmless; take the rest of the file.
        ff = d[first:]
        if len(ff) < 4096:
            return None, "payload too small"
        return ff, (first, len(ff), 0)
    ff = d[first:nxt]
    if len(ff) < 4096:
        return None, "payload too small"
    return ff, (first, len(ff), len(d) - nxt)


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else DEFAULT_DIR
    outdir = sys.argv[2] if len(sys.argv) > 2 else OUT_DIR
    verify = "--verify-main" in sys.argv
    os.makedirs(outdir, exist_ok=True)
    files = []
    if os.path.isdir(src):
        for fn in sorted(os.listdir(src)):
            if fn.startswith("ff_") and fn.endswith(".ifs"):
                files.append(os.path.join(src, fn))
    else:
        files = [src]

    ok = bad = skipped = verified = 0
    for p in files:
        fn = os.path.basename(p)
        tok = token_of(fn)
        if not tok:
            skipped += 1
            continue
        ff, info = extract(p)
        if ff is None:
            print("SKIP %-52s %s" % (fn, info))
            bad += 1
            continue
        out = os.path.join(outdir, tok + ".ff")
        open(out, "wb").write(ff)
        ok += 1
        note = ""
        if verify:
            mp = os.path.join(MAIN_DIR, tok + ".ff")
            if os.path.isfile(mp):
                ref = open(mp, "rb").read()
                if ref == ff:
                    note = " MATCH main/"
                    verified += 1
                else:
                    note = " MISMATCH main/ (ref %d, got %d)" % (len(ref), len(ff))
        print("OK   %-52s -> %-28s %9d B  (magic@%d, tail=%d)%s"
              % (fn, os.path.basename(out), len(ff), info[0], info[2], note))
    print("done: ok=%d bad=%d skipped=%d verified_main=%d out=%s"
          % (ok, bad, skipped, verified, outdir))


if __name__ == "__main__":
    main()
