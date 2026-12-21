# -*- coding: utf-8 -*-
"""离线复算 configStringChecksum（0x661A30 折叠）。

输入两种格式：
  1) 宿主转储（OL_SV_CKS_DUMP）：文本行
         G<TAB>name<TAB>subtype<TAB>sortkey<TAB>count
         S<TAB>string
  2) 客户端探针 ncs_groups.json（列表，每项含 name/subtype/sortkey/count/strings）

折叠规格（字节级验证于 2026-12-12）：
  seed = 0x2ED8BF1B
  对象按 (sortkey, subtype, name) 排序（比较器 0x661980）
  跳过 subtype == 0xF 的对象
  对每个对象的字符串按数组顺序：acc = zlib.crc32(str, acc)

例：
  python -X utf8 tests/verify_fold.py build/cs_dump2.txt 0x9EAF0C86
"""
import json
import sys
import zlib

SEED = 0x2ED8BF1B
SKIP_SUBTYPE = 0xF


def load_host_dump(path):
    groups, cur = [], None
    with open(path, encoding="utf-8", errors="replace") as f:
        for line in f:
            if line.startswith("G\t"):
                parts = line.rstrip("\n").split("\t")
                cur = {
                    "name": parts[1],
                    "subtype": int(parts[2]),
                    "sortkey": int(parts[3]),
                    "count": int(parts[4]),
                    "strings": [],
                }
                groups.append(cur)
            elif line.startswith("S\t") and cur is not None:
                cur["strings"].append(line[2:].rstrip("\n"))
    return groups


def load_client_json(path):
    with open(path, encoding="utf-8") as f:
        data = json.load(f)
    out = []
    for g in data:
        if g.get("hit", 1) <= 0:
            continue
        out.append({
            "name": g.get("name", ""),
            "subtype": int(g.get("subtype", 0)),
            "sortkey": int(g.get("sortkey", 0)),
            "count": int(g.get("count", 0)),
            "strings": list(g.get("strings") or []),
        })
    return out


def dedupe(groups):
    """同一对象可能在多次折叠里被重复捕获：按 (name, sortkey, subtype) 去重。"""
    seen, out = set(), []
    for g in groups:
        key = (g["name"], g["sortkey"], g["subtype"])
        if key in seen:
            continue
        seen.add(key)
        out.append(g)
    return out


def fold(groups, seed=SEED):
    acc = seed
    ordered = sorted(groups, key=lambda g: (g["sortkey"], g["subtype"], g["name"]))
    for g in ordered:
        if g["subtype"] == SKIP_SUBTYPE:
            continue
        for s in g["strings"]:
            acc = zlib.crc32(s.encode("utf-8", "replace"), acc) & 0xFFFFFFFF
    return acc


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    path = argv[1]
    expected = int(argv[2], 0) if len(argv) > 2 else None
    groups = load_client_json(path) if path.lower().endswith(".json") else load_host_dump(path)
    uniq = dedupe(groups)
    value = fold(uniq)
    contrib = sum(1 for g in uniq if g["subtype"] != SKIP_SUBTYPE and g["strings"])
    print("groups=%d unique=%d contributing=%d" % (len(groups), len(uniq), contrib))
    print("fold=0x%08X (seed=0x%08X)" % (value, SEED))
    if expected is not None:
        print("expected=0x%08X -> %s" % (expected, "MATCH" if value == expected else "MISMATCH"))
        return 0 if value == expected else 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
