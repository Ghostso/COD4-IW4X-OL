# 角色外观的线上落点：快照 Section 4（clientInfos 0x471560）

> 2026-12-12 · 纯离线实现 + 镜像解码自测（576/0 全绿）
> 代码：`src/Codol/ClientInfo.cs`、`src/Codol/MotionSnapshot.cs`（Section 4）、
> `src/Engine/ClientLogic.cs::RefreshClientInfo`、`src/Engine/LoadoutConfig.cs`
> 配置：`config/combat_server.cfg` 的 `clientinfo_*`

## 0. 一句话

角色**不在** playerState 246 字段里，也**不在** `cs[0]` 的反斜杠键里；
它是快照中 **per-client clientInfo 记录**（客户端 `CL_ParseClientInfos 0x471560`，
结构 stride `0x160` = 352B，字段表 `entityState_c @ 0xDA8078`，87 项）。
本版按本 build 客户端自己的解析器把这条记录编码进 Section 4。

## 1. 线格式（逐位，来自本 build 反汇编）

外层（`0x471560`；与 `writeClientNumber` 报告 337 一致）：

```text
loop {
    bit  1 = 还有一个条目 / 0 = 段结束
    bit  1 = 客户端号 = 上一条 +1 / 0 = 5 位绝对号
    [5 位]（仅绝对时）
    bit  1 = 提到但跳过 / 0 = 字段块跟随      ← 零售从不发 1
    if 0: 字段块（MSG_ReadDeltaFields 0x670FF0）
}
```

字段块（`0x670FF0`）：

```text
bit  1 = delta 路径 / 0 = 全量（从基线整体拷贝）
7 位  = 变更字段数（bsr(87)=6 -> 7 位）
每个变更字段（索引严格递增）：
    一元跳号： (idx - last - 1) 个 0 + 一个 1      ← 0x670CB0 mode=1
    值编码：   0x6701D0 默认分支（codec>0）：
               value == 0 -> 1 个 0 位
               否则        -> 1 个 1 位 + bits 位 (value ^ (baseline & mask))
```

`writeUnsignedDelta` 三项（报告 323 §6）与上面的值编码逐字一致；`baseline` 是
客户端当前 clientState 里该字段的值（= 服务端上一帧写出的值）。

## 2. 本版用到的字段（全部 codec>0，无需实现浮点/负 codec）

| idx | 位宽 | clientState 偏移 | 语义 |
| ---: | ---: | --- | --- |
| 17 | 4 | +0x150 | modelIndex（有效 1..0xF；0 = 不写模型名 → 玩家不可见） |
| 18 | 1 | +0x154 | faction（0/1） |
| 19 | 1 | +0x158 | female（0/1） |
| 20 | 16 | +0x7C | characterItemId（角色 item id，如 545=cha_infbasea） |
| 21..32 | 32×12 | +0x4C.. | 384 位装备掩码（「该角色 optionList 下标」的位图） |
| 36 | 11 | +0x04 | team（必须 1/2；否则 `sub_53F5F0` 返回 0） |
| 40 | 10 | +0x14 | bodyModel（模型 configstring 带基址 2568 的索引） |
| 56 | 5 | +0x15C | color（有效 0..3） |

> 掩码必须由“装备 item id → 该角色 optionList 下标”计算；**不能**把原始 item id
> 当位图/下标发送（会画出与 loadout 无关的部件）。算不出就发全 0，让客户端用该角色
> 默认套装。大厅可在 `loadout.json` 里给 `character_mask`（12 个 u32）。

## 3. 发送纪律（报告 341/348）

- **未变化的条目完全不提**（段里只写终止位 0）。零售 corpus 里 clientInfos 段在
  66% dm / 46% war / 85% clash 快照上完全为空；“提到但没变化”形式零售 0 次。
- 变化时按**整条记录**与上一帧基线比较，只列变化字段。
- 索引必须严格递增；乱序会把同一消息里之后的每个条目一起失步。
- `ShouldSend()` 先过客户端 `validCharacterCustomization` 门槛：
  modelIndex 1..0xF、faction≤1、color≤3、team 1/2、characterItemId 或掩码非零；
  任一失败**不发**（与旧行为逐字节相同），而不是发半条让客户端丢弃。

## 4. 生命周期接线

```text
ClientLogic.PumpSnapshot
  if (clientinfo_enable && s.ClientEntered && s.SnapshotSent)
      RefreshClientInfo(s)                  // loadout/配置 -> 期望值
      currentOpts.ClientInfo = s.ClientInfo
  ... BuildVerifiedMotionSnapshot -> Section 4 = WriteSection(w)
  if (!usedPrime && LastWriteHadEntry) MarkSent()   // 进场 blob 替换体时不提交
```

- `ClientEntered` = 客户端回 `gamestateupdate 6`；此前不发（客户端进世界会清空状态，
  见报告 426）。
- `ClientSession.ResetForNewRound()` 调 `ResetBaseline()`：新一局客户端 clientState
  清零，服务端基线也必须回到“从未发送”。
- 进场 blob（snapv00）替换编码体时**不**提交基线，下一帧会重新写入。

## 5. 配置

```ini
clientinfo_enable = 1        # 本版开启；改回 0 = 与旧行为逐字节相同（可随时回退）
clientinfo_model_index = 6   # 1..15；零售实测 6/7/8
clientinfo_faction = 0
clientinfo_female = 0
clientinfo_color = 0
clientinfo_team = 1          # 必须 1/2
clientinfo_body_model = 0    # 模型 configstring 带（基址 2568）索引
clientinfo_character_item = 545   # loadout 未给角色物品时的回退（545=cha_infbasea）
clientinfo_mask =            # 12 个 u32；留空 = 全 0 = 角色默认套装
```

角色 item id 的优先级：`loadout.json` 的 `character_items[0]`（= 客户端 loadout
记录字 12，报告 241）→ `clientinfo_character_item`。掩码优先级：
`loadout.json` 的 `character_mask` → `clientinfo_mask` → 全 0。

## 6. 离线证据

自测分节 `[22] 角色外观（快照 Section 4 clientInfos 0x471560）`：

- 门槛 6 项（modelIndex 0/16、空角色、team 0、color 4、faction 2）；
- 无效 → 段只有 1 个 0 位（旧行为不变）；
- 首次条目 **83 位** 的逐位形状（头 1/1/0/1、计数 3、idx17 一元跳号、值 6）；
- **独立镜像解码器**（0x471560 + 0x670FF0 + 0x670CB0 + 0x6701D0 默认分支）
  往返：model/item/team；未列字段保持基线；
- 无变化 → 单 0 位（零售语义）；
- 变更重发：item 545→686 + 掩码 word0=bit3，按基线 XOR 解码正确；
- 32 位掩码 / 10 位 body / 5 位 color 边界往返；
- 快照接线：带条目 vs 不带 → `bitLength` 恰好 +82；无效外观 → 完全相同；
- 原有黄金字节对照 `tests/check_snapshot_golden.ps1` **GOLDEN ALL OK**（默认路径未变）。

## 7. 仍未闭合（live 才能验）

- 客户端是否真的按 characterItemId 解析出模型名（取决于客户端 `mp/coCharItems/*.csv`），
  以及 field 40 的 body model 带是否需要同时发布（基址 2568）。
- modelIndex 6/7/8 的选择器语义（装饰性；对“身体是否渲染”不是必要条件）。
- 实体侧引用：玩家实体 `entityState +0xA0 = clientNum`（本版不发实体，单玩家不受影响）。
