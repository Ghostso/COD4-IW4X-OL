# 重新规划：下一阶段「协议整合」执行计划（离线优先）

> 2026-12-12（重规划）。修正上一次的执行错误：**不把"下一阶段目标"当成"现在上实机拔桥去测"**。
> 核心执行原则：**离线优先**；实机拉起只做"已离线验证通过的改动的最终验收"，单次、有目的。
>
> ★ 2026-12-12 更新：**ol_bridge 已整体移除**（用户指令：移除桥，桥的内容由引擎服原生承担）。
> - C# 侧：`EngineBridge.cs` 删除，`engine_bridge` 配置键、`--bridge-e2e`、`SectionEngineBridge` 全部删除；
> - 宿主侧：`ol_bridge.c/h` 删除，`OL_BRIDGE*` 环境变量与调用点移除，CMake 源清单同步；
> - 拉起脚本：不再传桥参数，dedi 监工恒启（引擎宿主保留为权威玩法来源 + configStringChecksum 计算）。
> - 引擎镜像原生协议审计（2026-12-12）：DTLS 握手（含服务端响应侧）/加解密/netchan 发送库原生存在，
>   但 OOB 服务端应答、usercmd 读、gamestate 写、快照发送四块**不存在** ⇒ 协议由 C# 引擎服原生承载。

---

## 0. "不再使用桥接"的最终落地（已完成）

桥（`ol_bridge` + dedi 中继）原先承担两件事，现在都已由引擎服原生承担：

1. **把引擎位置塞进快照** → 已删。快照由 C# 按 `battle_server.py` 规格原生生成，位置交给客户端预测。
2. **引擎做权威游戏逻辑** → 由 C# `GameWorld`/`GameMode`/`Pmove` 原生承担（移动积分、碰撞 trace、
   命中/伤害/击杀/计分/连杀）。引擎宿主保留为**权威玩法来源**（后续通过干净结果接口对接），
   不再做每帧位置注入。

⇒ 协议（OOB/gamestate/usercmd/快照/mask）完整由 C# 引擎服承载；引擎镜像审计已确认
服务端应用层四块不在 319 客户端镜像里，因此这不是"少做了一层"，而是唯一可行路径。

## 1. 执行原则（这次必须守住）

1. **离线优先**：能在离线（字节对照 / 单测 / 离线 sim / `--selftest`）验证的，先在离线做，绝不上实机试。
2. **实机只做验收**：一个改动**离线通过后**，才做**一次**单次拉起做最终验收；每次只验收一个明确点。
3. **不拔工作组件做实验**：实机链上正在工作的流程，不在实机上摘掉做"测试"。
4. **改位流必须字节对照**：任何快照/playerState 编码改动，先让「参考 builder」与「C# builder」对同一状态**逐字节一致**再合入。
5. 只改副本、不改原文件；启动 flake（rc=0 t≈4s）重试即可。

## 2. 离线验证体系（先把"尺子"造出来）

- **A. 黄金字节对照器（核心）**：固定一份 playerState/Equipment（含武器槽、clips、owned、视角、ground 等），分别用
  - 参考 `REF_LOBBY_KIT\battle_server.py` 的 builder，与
  - C# `MotionSnapshot` 的 builder
  生成快照体，**逐字节比较**，输出首个差异位的字段/比特。**目标：C# builder 与参考字节完全一致。**
- **B. 离线回归**：`CODOLCombatServer.exe --selftest`；新增一个"快照 golden"自测项（把 A 的结果固化进自测）。
- **C. 离线 sim**：C# `GameWorld` 可在无客户端下推进，用于验证移动/命中/计分逻辑。

## 3. 实现规格（参考 `battle_server.py`，做编码时的唯一依据）

| 项 | 参考做法 |
|---|---|
| 移动 | **客户端权威**：非首帧省略 idx8(x)/idx10(z)/idx11(y)/idx13(vy)/idx14(vx)；或 `mirror_predicted` 回显客户端自身预测。 |
| 玩家实体 | **不发**（Section-3 = bits(0,1)+(0,1)+2047）。 |
| 武器 | 全在 playerState：idx39 选中武器(11b)；idx21-24 武器槽(present1;cap>0→1+weapon11 else 0)；**idx84 必须先 `w.index(84)`** 再写 clips/owned/reserve。 |
| 不发字段 | 不发 idx83(pm_type)/idx219。 |
| ground | idx61 恒 2047。 |
| serverTime | 严格单调 1000+(now-epoch)*1000。 |
| pm_type | 不发（客户端原生 0 会走）。 |
| 视角 | 回显 idx18/19/29。 |
| 默认武器 | custom1 = 1156。 |
| 封装 | payload=[seq][state]，mask=(seq^1) 与已确认可靠命令逐字节混合。 |

## 4. 阶段计划（离线为主，实机只在末尾验收）

### P0 冻结基线 ✅（已完成）
- 备份当前"能进对局"的 C# 副本与 cfg 到 `_CODOL_CS_RELIABILITY_20261212_ENTERING`。

### P1 黄金字节对照器 + 修 C# 编码（**纯离线**）
- 造 A（对照器）；把 C# `BuildVerifiedMotionSnapshot` 修到与参考**逐字节一致**（idx84 标记、idx21-24 槽、去 idx83/219、idx61=2047 等）。
- 固化为自测项（B）。**全程离线，不实机。**
- 产出：武器/playerState 编码正确性的**离线证明**（字节一致）。
- 验收：`--selftest` 全绿且新增 golden 项通过；离线对照零差异。

### P2 移动权威（离线设计 + 字节验证，再一次实机验收）
- 方案：纯客户端权威（omit）或 `mirror_predicted`（需客户端 predicted.bin 探针，先评估是否必需）。
- 离线：用 A 验证 omit 语义/字段；用 C 离线 sim 看逻辑。
- 实机：**一次**单次拉起，验收"进对局 + 客户端自走 + 不橡皮筋"。

### P3 角色/武器/背包同步（离线解析 + 编码）
- 把大厅 loadout（`.gsc.bin`/背包命令）解析进 C# playerState（角色/模型/皮肤/武器槽/clips/owned）。
- 离线：解析 + 用 A 验证写入的编码正确。
- 实机：一次验收"手里有枪 + 角色/背包对"。
- **2026-12-12 进度**：
  - ✅ loadout 边车（`config/loadout.json`）+ DedicatedControl 控制面（TCP 28961，v2）
    已把 2 class × 2 武器（id/name + clip/reserve + 6 附件）与 12 个角色物品写进会话。
  - ✅ **角色线上落点已实现**：快照 Section 4 clientInfos（0x471560，stride 0x160），
    字段 17/18/19/20/21..32/36/40/56；编码器 + 独立镜像解码器，自测 576/0。
    见 `docs/CLIENTINFO_CHARACTER_WIRE_20261212.md`。`clientinfo_enable=1`。
  - ⬜ 武器 configstring：本 build 的武器带基址是 **5960（不是 5362）**，条目是
    `** <base> <value8> <value9> <附件…>` 数字编码，动态段由客户端 gamestate 第二趟分配；
    历史上加 CS_WEAPONS 会把 gamestate 打坏（clientState 冻在 7）。未解决。
  - ⬜ ET6 持枪实体（`living_weapon_entity`）与第一人称 viewmodel 索引未做。

### P4 权威游戏逻辑（引擎/模拟权威，离线 sim）
- 命中/伤害/击杀/计分/回合/时间/模式规则/技能(perk)/连杀：服务器权威。位置由客户端报告、服务器做 trace 与规则。
- 离线：C# 离线 sim（`--selftest` 的 Game/Pmove 分节）验证"开火→命中→伤害→击杀→计分→连杀"链路。
- 实机：分点验收（先命中/击杀，再技能/连杀/模式）。

### P5 实机集成验收（单次拉起，只验收已离线过的东西）
- 动态多地图、对局结束/开始、稳定性。

## 5. 验收标准（终态）
角色/武器/所有多人模式/出生点/移动/开火命中/技能/连杀全部正常；位置客户端预测、命中计分技能连杀模式服务器权威；动态图；无黑屏/卡加载/橡皮筋。

## 6. 风险
- 编码改错：靠 A 字节对照 + 自测拦截（上次手动改错就是没对照）。
- 实机误用：守住"实机只验收、不试"。
- mirror_predicted 需探针：P2 先评估，非必需则走纯 omit。
- 战役图 CM 残缺：影响"服务器权威命中"，留到 P4 单独评估（不影响客户端移动）。
