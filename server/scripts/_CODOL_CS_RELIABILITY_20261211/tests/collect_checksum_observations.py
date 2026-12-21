# 从历史实机 run 里收集客户端的 configStringChecksum 观测值。
#
# 数据点 = chain.txt 里的 `★地图校验 收到=0x.. 客户端期望=0x..` 行；
#   只收 **收到 != 0**（= 客户端已解析到我们的 gamestate）且 **期望 != 0** 的行，
#   因为前端阶段（未收 gamestate）的期望值是前端 zone 集的，不是战斗图的。
# 归属 = 该 run 的 kit/active_room.json 的 (map, game_type)。
#
# 用法: python -I -X utf8 collect_checksum_observations.py <runs_dir> [since_yyyymmdd]
import json, os, re, sys

RUNS = sys.argv[1] if len(sys.argv) > 1 else r"D:\BaiduNetdiskDownload\使命召唤OL\run_codol_001\runs"
SINCE = sys.argv[2] if len(sys.argv) > 2 else "20261120"
PAT = re.compile(r"地图校验\s+收到=0x([0-9A-Fa-f]+)\(\d+\)\s+客户端期望=0x([0-9A-Fa-f]+)\(\d+\)")

agg = {}   # (map,gt) -> {value: {'count':n,'runs':set()}}
for name in sorted(os.listdir(RUNS)):
    d = os.path.join(RUNS, name)
    if not os.path.isdir(d) or not name.startswith("ONCE_"):
        continue
    if name[5:13] < SINCE:
        continue
    room = os.path.join(d, "kit", "active_room.json")
    if not os.path.isfile(room):
        continue
    try:
        rj = json.load(open(room, encoding="utf-8"))
    except Exception:
        continue
    mp = str(rj.get("map") or "")
    gt = str(rj.get("game_type") or "")
    chain = os.path.join(d, "chain.txt")
    if not mp or not os.path.isfile(chain):
        continue
    seen = {}
    try:
        with open(chain, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                if "地图校验" not in line:
                    continue
                m = PAT.search(line)
                if not m:
                    continue
                got = int(m.group(1), 16)
                exp = int(m.group(2), 16)
                if got == 0 or exp == 0:
                    continue
                seen.setdefault(exp, 0)
                seen[exp] += 1
    except Exception as e:
        print("ERR", name, e)
        continue
    for exp, cnt in seen.items():
        slot = agg.setdefault((mp, gt), {}).setdefault(exp, {"count": 0, "runs": set()})
        slot["count"] += cnt
        slot["runs"].add(name)

for (mp, gt), vals in sorted(agg.items()):
    print("%s / %s" % (mp, gt))
    for exp, v in sorted(vals.items(), key=lambda kv: -kv[1]["count"]):
        runs = sorted(v["runs"])
        print("    0x%08X  hits=%d  runs=%s%s" % (exp, v["count"], ",".join(runs[:4]),
                                                  "" if len(runs) <= 4 else ",...(%d)" % len(runs)))
