# -*- coding: utf-8 -*-
# 黄金字节对照 —— 参考侧：用 REF_LOBBY_KIT/battle_server.py 忠实 builder 生成快照体。
# 用法: python gen_snapshot_ref.py [case]    case in {c1,c2,c1delta,c2delta}
#   c1/c2      : custom1/custom2 背包，first=True 入场帧，omit=False（含位置）
#   *delta     : first=False 差分帧，omit=True（客户端权威，省位置）
import sys, os
REF = r"D:\BaiduNetdiskDownload\使命召唤OL\REF_LOBBY_KIT"
sys.path.insert(0, REF)
import battle_server as bs
bs._OMIT_VIEWANGLES = False   # 强制忠实默认

def make_eq(c2):
    eq = bs._Equipment()   # custom1 默认
    if c2:
        eq.slots = [bs._Slot(1157, 1112, 36, 59, 5),
                    bs._Slot(1158, 646, 15, 90, 8),
                    bs._Slot(317, 317, 0, 800, 0)]
        eq.selected_slot = 0
        eq.backpack = 2
        eq.weapon_time = eq.weapon_delay = eq.weapon_state = 0
        eq.event_sequence = 0
    return eq

case = sys.argv[1] if len(sys.argv) > 1 else "c1"
c2 = "c2" in case
first = "delta" not in case
omit = not first
eq = make_eq(c2)
data, bits = bs._build_motion_snapshot(
    0, 1000, 0, first,
    10.0, 20.0, 30.0, 1, 2, 3,
    4.0, 5.0, 0.0, False, eq,
    omit_motion=omit)
out = os.path.join(os.path.dirname(os.path.abspath(__file__)), "snap_ref_%s.bin" % case)
open(out, "wb").write(data)
print("ref[%s] bytes=%d bits=%d" % (case, len(data), bits))
