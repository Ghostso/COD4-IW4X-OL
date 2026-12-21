# 逻辑侧 M0–M4 实现说明（2026-11-16）

范围：`CODOL-Combat-Server-v0.1` 服务端权威逻辑。协议/快照线格式未改动（除显式关闭的
`emit_alt_weapon` 选项）；所有功能都有离线自测。

## 已完成

### M0 战斗闭环
- `GameWorld.ProcessShot(shooter, WeaponDef, out ShotResult)`：
  - 从眼睛 (z+60) 沿 yaw/pitch 发射；
  - 先做世界 trace（`contents = Bullet 0x02806001`，playerclip 不挡子弹）；
  - 再找最近玩家圆柱体（半径 15、高 72、头部带 55..72），世界命中距离更近则挡枪；
  - 距离衰减、头部 ×1.5（按武器定义可覆盖）、出生保护吸收；
  - 击杀：`Kills/Deaths/Score` + 模式 `OnKill`（团队分）。
- 开火已接线：`ClientLogic` 收到 `Equipment.Step()` 的开火返回值后调用 `ProcessShot`；
  之前 `ProcessWeaponFire` 是**无调用点**的死代码。
- 死亡/重生：3 秒后自动重生、出生保护、日志；队伍/模式见下。

### M1 PVP 基础
- `GameMode`（`src/Engine/GameMode.cs`）：FFA / TDM / Coop / DOM / SD / CTF 模式族。
- 队伍自动平衡（`TeamCount`）、按击杀的团队分、分数/时间上限、胜负判定。
- 出生点：`spawn_points` 列表，选离敌人最远的点；`spawn_protection_ms`。
- 多客户端：会话/实体表本身已支持 N 个（配置 `sv_maxclients`，默认仍为 1）。

### M2 武器/弹道/变形
- `WeaponRegistry`（`src/Engine/WeaponRegistry.cs`）：内置 1156/1157/1158/317，
  可用 `weapon_defs_file` JSON 覆盖（伤害/射速/弹匣/换弹/ADS/弹丸/散布/射程/衰减/头部倍率/
  `alt_weapon`/`transform_ms`）。
- `Equipment` 改用定义表建槽；`TryTransform`：变形键（默认 0x10000，[HYP]）上升沿切换到
  `alt_weapon` 形态，发事件 0x23/0x48，状态 16，计时 `transform_ms`；再按切回。
- `ps+0x3E4` 语义 = “当前武器的替代形态”，`Equipment.AltWeapon` 暴露；
  快照 `idx53` 通过 `emit_alt_weapon=on` 可选写入（默认关，因为会改字段序/黄金字节）。
- 注意：真实“自由”等武器的 id / alt id 仍需要从客户端日志或 L2 解码获得，填进
  `weapon_defs_file` 后才会真正生效。

### M3 目标模式（服务端规则，离线可测）
- DOM：占领点（半径/进度/归属），占领后每秒加分，到 `mode_score_limit` 结束。
- CTF：双方旗点，靠近敌方旗自动拾取、带回己方旗点得分并复位；携带者死亡旗回位。
- SD：炸弹点；攻方在点内按住 USE（按钮 0x2）下包 `plant_time` 秒，`bomb_timer` 后爆炸；
  守方按住 USE `defuse_time` 秒拆除；回合胜者加分，`mode_score_limit` 视为回合上限。
- 位置来自 `objective_points`（空则围绕 spawn 生成默认点）。

### M4 PVE
- 波次：`GameMode.TickCoop` —— 每波 `pve_bots_per_wave` 个 bot、共 `pve_waves` 波；
  清空后 `pve_wave_delay` 秒下一波；全部清空玩家胜。
- Bot：`GameWorld.SpawnBot/UpdateBot`，槽位从 1000 起（不占玩家槽），
  直线接近最近玩家、进入 `pve_bot_range` 后按 `pve_bot_attack_ms` 开火（复用 ProcessShot）。
- 靶场：`pve_waves = 0` 即关闭波次（默认配置保持 0，避免实机链路被看不见的敌人攻击）。

## 明确限制（不要当成“已完成”）
1. **快照/协议没有队伍、比分、目标、bot 的线格式**。以上规则只在服务端逻辑/日志/自测里成立；
   客户端界面（比分板、目标图标、bot 模型）需要新的消息/实体复制协议或实机抓包才能接。
2. 目标点坐标、出生点、bot 刷怪点目前来自配置；地图里的真实实体/导航数据仍未解出。
3. Bot 无寻路/遮挡感知（直线移动，可能穿墙）；需要地图碰撞/导航数据后升级。
4. 武器真实数值（伤害/射速/换弹）仍需 weaponDef 表（`.ff` L2 或运行时 dump）；
   内置值只是参考实现的占位。
5. 变形武器的按键位 0x10000 是 [HYP]，需客户端日志确认；`emit_alt_weapon` 默认关。
6. `client_movement=1`/`vertical_sim=off` 等既有实录开关仍按原样生效；M0–M4 不会改变它们。

## 自测
`--selftest` 分节新增 `SectionGameLogic`（GA–GL）：射击遮挡/命中部位/伤害、TDM/FFA 胜负、
出生点/保护/重生、时间结束、武器定义/多弹丸/衰减、变形链、DOM/CTF/SD、PVE 波次/Bot AI。
本轮结束：**441 项全绿**（原 375；含 2026-11-16 追加的真实 clipmap 分节 R）。


