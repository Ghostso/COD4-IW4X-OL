# 快照 9→10 卡点定案与修复（2026-12-12）

## 结论

**clientState 停在 9（CA_PRIMED）的根因是快照体的三处位编码错误，第一处发生在武器槽 idx21。**
不是“背包从三把枪变成一把枪”，而是武器槽字段的**写法**错了。

| # | 缺陷 | 真格式（证据） | 当时的“参考对齐”体 |
|---|---|---|---|
| 1 | **idx21..24 武器槽** | codec −94：`bit(1)` → `MSG_ReadByte()` 读 **8 位事件码** → width=EVW[code] → `bit(1)` → `bits(width)`（反汇编 `0x66FB60`；`0x66ED70` 只推进字节游标） | `bit(1)+bit(1)+bits(11)`，**少了 8 位事件码** |
| 2 | **count 高水位** | `count` 读 8 位，`nfields=count-1`，循环 `while idx < count-1`（`0x672035/0x67204B/0x672146/0x67214C`） | 声明 `count=220` 却只写到 idx84 |
| 3 | **owned 空槽** | 空槽只读 **1 位**（`0x673315` 占用位=0 直接进入下一槽；SPEC_FINAL §3.2） | 写 `1+12=13` 位 |

任一处都会让客户端把后续位流当成别的字段/字段索引，最终读越界；`0x4724A7`
`cmp [esi],0 / jne 0x47281A` 直接绕过 `0x472810` 的 `mov [client+0x3BE4],1`，
所以永远到不了 CA_ACTIVE(10)。

## 三方离线验证

用已验证解码器（`_wf_snap_verify_20261211/_full_dec.py` + `_verify_2697snap_20261116/decode_ps.py`；
该解码器对真实 trace 173/173、活体帧 snapv00 干净解出）解码：

| 帧 | 结果 |
|---|---|
| snapv00（真实服务端 135B） | 干净；`present` 含 21..24/83/219，tail/clip/owned/reserve 完整，remaining=25 |
| A2 SPEC 编码器（旧体同型 146B） | 干净；remaining=30 |
| **旧 C#（实机 15/15 进 10）** | 同型；实机日志 139B/1099（ONCE_20261211_224717）与 146B/1154 |
| **修复前的当前体 141B/1118** | idx21 之后字段索引跳到 32，113 个幻影字段读到 219，尾部段全 None，141B 吃满 |

## 为什么旧“黄金字节对照”没抓到

`tests/gen_snapshot_ref.py` 是 `REF_LOBBY_KIT/battle_server.py` 的移植，而该参考实现
在 idx21/owned/count 三处与客户端真格式不符。以它为 oracle 的 `GOLDEN ALL OK` 是**假阳性**。
真正的 oracle 是 `_full_dec.py` + snapv00 + 反汇编。

## 已修（副本 `_CODOL_CS_RELIABILITY_20261211`）

`src/Codol/MotionSnapshot.cs` 的 `BuildVerifiedMotionSnapshot`（实机路径；
`SnapshotOptions.VerifiedEntrySnapshot` 默认 true）：

- idx21..24 恢复 `Bits(1) + Bytes(事件码) + Bits(1) + Bits(11)`；
- 恢复 idx83（pm_type）与 idx219（含 `1.0f/5/100/100` 块），`count=220` 一致；
- clip 每项按 SPEC §3.1（`4bit idx + 11bit weapon + 2×(bit+9) + more`），值用 weapon（真 trace 1157/1158）；
- owned 空槽 1 位；reserve 不变；idx61 恢复 `OnGround ? 2046 : 2047`；
- `omit_viewangles` 恢复“仅首帧省略”。

> 注：`BuildCore`（`Build()`，`verified_entry_snapshot=false` 的旧路径，实机不用）仍是
> 141B/1118 的旧形态；默认配置不会走它。

## 验收

- 自测：`CODOLCombatServer.exe --selftest` → **通过 578 / 失败 0**（新增 125B/986、139B/1099 两条锚点）。
- 位级：`python -X utf8 tests/check_snapshot_spec.py` → **SNAPSHOT SPEC ALL OK**
  （c1 125B / c2 139B / c1delta 103B / c2delta 117B，全部解到 idx219 + tail/clip/owned/reserve）。
- `tests/check_snapshot_golden.ps1` 已改为委托新检查器。

## 仍需实机确认

一次受权单次拉起，验收判据：**clientState 9 → 10**，随后把 `clientinfo_enable` 改回 1 验证角色段。
`config/snap_prime_n.txt` 当前为 0（关进场 blob）；如仍停在 9，再单独试 blob=1（历史机制），
但**不要**与本次编码修复同时改。
