# 外部方案 原生 GSC 脚本复用分析报告

- 分析对象：`D:\BaiduNetdiskDownload\使命召唤OL\_外部方案_MIRROR_20261213`（外部方案 镜像，只读分析，未修改任何文件、未拉起任何游戏或服务）
- 分析环境：CODOL 3.19 build 1649370，C# 独立服 `CODOLCombatServer.exe`（UDP 28960，权威帧循环 128Hz），GameWorld 目前仅做运动学积分，**不执行 GSC**
- 结论日期：基于镜像内 `manifest.json` / `LOCAL-RUNTIME.json` / 全部脚本实读与逐对 diff
- 说明：所有行号均为实读文件的 1 基行号；"未验证"表示镜像内没有可直接确证的证据

---

## 0. 执行摘要（TL;DR）

| 问题 | 结论 |
|---|---|
| native-scripts 和 reference-scripts 是什么关系 | 两套并行的脚本树：**reference-scripts（1341 个文件）是"第三方运行时原始存档"**，**native-scripts（700 个文件）是 外部方案 本地 worker（`codol_dedrun.exe`）实际装载的项目改造版**，二者有 144 个同路径文件由 native 覆盖 reference |
| 只拷 native-scripts 能否跑 | **不能**。native 树在 MP 路径下缺失 `_globallogic`、`_spawnlogic`、`_gameobjects`、`_gamescore`、`_hud_util`、`_teams`、`_persistence`、`_hostmigration` 等被直接调用的脚本；且大量 `codol_*` 调用依赖 worker exe 提供的引擎内建函数；C# 服本身不执行 GSC |
| war.gsc 的 scorelimit 7500 在哪一侧 | **在 reference 树**（`reference-scripts/.../war.gsc:42`），native 树是 100（`native-scripts/.../war.gsc:42`）。这一点与任务书中的假设相反，详见 §3.1 |
| 最高优先级复用对象 | `_damage.gsc` 击杀链 → `_rank.gsc`/`_gamescore` 计分 → `war.gsc`+`_spawnlogic` 出生 → `_gamelogic` 状态机，全部**移植到 C#**（B 级），不存在"直接部署"路径 |
| 许可证 | 项目层为非商业许可（`LicenseRef-CODOL-Ember-NonCommercial-1.0`）+ AGPL-3.0 双重约束；reference 树是第三方原始档，**只能研究，不可随服分发** |

---

## 1. native-scripts 与 reference-scripts 的关系

### 1.1 清单事实（来自 `native/manifest.json` 与 `native/*.files.json`）

`native/manifest.json:47-64` 的 `script_sets` 定义了两个脚本集：

| 属性 | native-scripts | reference-scripts |
|---|---|---|
| 文件数 | **700** | **1341** |
| 归档 | native-scripts.zip（2,134,227 字节） | reference-scripts.zip（4,250,749 字节） |
| 清单 | native-scripts.files.json（112,971 字节） | reference-scripts.files.json（213,352 字节） |
| rights_class | `mixed-project-and-retained-runtime-scripts` | `unmodified-retained-runtime-script-archive` |
| exclusion | `readable-required-runtime-and-notice-obligations` | `third-party-runtime-original` |

文件类型统计（实读两个 files.json）：

| | native-scripts | reference-scripts |
|---|---|---|
| .gsc | 694 | 1198 |
| .csv | 1 | 86 |
| .txt | 4 | 23 |
| .atr / .shock / 其他 | 1 / 0 / 0 | 18 / 12 / 4 |

两树**同路径文件 144 个**（即 native 覆盖 reference 的部分），native 独有路径 556 个。`native/README.txt` 明确要求："The original reference script archive and its manifest remain byte-identical; keep all notices. **Prepare both script archives once** using their exact manifest definitions and checked restore routine."——即运行时组合模型是：**reference 存档作为基底，native-scripts 作为覆盖层**。

`content/script-composition.json` 列出的是 native-scripts 的 700 个文件（含 path/bytes/sha256），快照内 700 个条目的 `replaces_native_component_script` 全部为 `false`；`platform_source_revision` 与 manifest 一致（`c1cb746015b2ead76cda361b938f39d16c41e237`）。

### 1.2 两树的 MP gametypes 覆盖对比

`maps/mp/gametypes/` 目录实读：

- **native**：34 个条目（7 个模式脚本 `cha/conf/dm/dom/sd/train/war.gsc` + 25 个 `_*.gsc` + `war.txt` + `_gametypes.txt`）
- **reference**：76 个条目（15 个模式 .gsc + 58 个 `_*.gsc` + txt 元数据）

### 1.3 war.gsc 的运行时依赖在哪套树里

以 native `war.gsc` 的实际引用为准（含 `#include` 与 `maps\mp\gametypes\xxx::yyy()` 调用）：

| 依赖 | native-scripts | reference-scripts | 说明 |
|---|---|---|---|
| `maps\mp\_utility`（include） | ✅ `maps/mp/_utility.gsc`（2949 行） | ✅ | 两树都有 |
| `maps\mp\gametypes\_hud_util`（include） | ❌（仅 survival/ 子树有一份） | ✅ `maps/mp/gametypes/_hud_util.gsc`（793 行） | MP 路径缺失 |
| `_globallogic::init/SetupCallbacks`（war.gsc:36-38） | ❌ | ✅（260 行） | **MP 路径缺失** |
| `_spawnlogic::placeSpawnPoints/addSpawnPoints/getSpawnpoint_*`（war.gsc:102-131） | ❌（仅 survival/） | ✅（2040 行） | **MP 路径缺失** |
| `_gameobjects::main`（war.gsc:113） | ❌（仅 survival/） | ✅（2241 行） | **MP 路径缺失** |
| `_gamescore::giveTeamScoreForObjective`（war.gsc:143） | ❌（仅 survival/） | ✅（453 行） | **MP 路径缺失** |
| `_rank::getScoreInfoValue`（war.gsc:140） | ✅ | ✅ | 两树都有 |
| `_gamelogic::endGame`（war.gsc:169） | ✅ | ✅ | 两树都有 |

native 树自己的的问题不止 war.gsc：native `_callbacksetup.gsc:209` 把 `level.callbackHostMigration` 指到 `_hostmigration::Callback_HostMigration`，而 `_hostmigration.gsc` 也只存在于 reference 树。

### 1.4 引擎内建依赖（worker exe 提供）

native 树大量调用 `codol_*` 前缀的**引擎内建函数**（GSC 内无定义、由 `native/codol_dedrun.exe` 的 GSC VM 注册）。实读提取到 60+ 个此类调用，例如：

- `_gamelogic.gsc`：`codol_humanentryready()`（L455）、`codol_recordFinalOutcome`、`codol_roundRestarting`
- `_damage.gsc`：`codol_creditWeaponXP`、`codol_recordDailyKill`、`codol_recordWeaponCounterKill164`、`codol_botReportDamage/Hit`
- `_class.gsc`：`codol_getLoadoutItem/Attachment/Camo/Perk/Killstreak/AmmoCount`、`codol_prepareLoadout`、`codol_applyLoadoutMelee/Sword`、`codol_isItemNameBanned`
- `_codol_bots.gsc`：`codol_botmatch`、`codol_botcount`、`codol_botsetupready`、`codol_roomTeam`、`loadBotWaypoints`
- `_weapons.gsc`：`codol_getEquipmentInfo`、`codol_weaponHasGPS`、`codol_isModelMounted`
- `_missions.gsc`：`codol_dailyKillEventsReady`

`native/manifest.json:6-42` 证实 worker 的性质：`"kind": "player-local-native-worker-candidate"`、`"required_gameplay_symbols_present": ["SV_ReceiveStats"]`、`engine_initialized: false`。

### 1.5 "只拷 native-scripts 能否运行"——结论

**不能，三个原因：** ① MP 路径缺 `_globallogic/_spawnlogic/_gameobjects/_gamescore/_hud_util/_hostmigration` 等被直接调用/包含的脚本（§1.3），war.gsc 在 `main()` 第一行就会因 `_globallogic::init()` 解析失败；② native 树的 `codol_*` 调用要求宿主是带这些内建的 worker（`codol_dedrun.exe`），标准客户端/服务器引擎没有；③ 我们的 C# 服 `CODOLCombatServer.exe` **不执行 GSC**——当前没有任何 GSC VM，拷贝任何 .gsc 到服务器目录都不会产生行为。

---

## 2. 核心脚本逐个分析

### 2.1 `war.gsc`（native，170 行）

| 函数 | 行号 | 职责 |
|---|---|---|
| `main()` | L31 | 模式入口：`_globallogic::init()`、`_callbacksetup::SetupCallbacks()`、注册 dvar（timelimit 10、scorelimit 100 等）、挂接 `level.onStartGameType/getSpawnPoint/onNormalDeath` 回调 |
| `onStartGameType()` | L69 | 布置出生点（`_spawnlogic::placeSpawnPoints("mp_tdm_spawn_allies_start"/"axis_start")`、`addSpawnPoints`）、设置地图中心、`_gameobjects::main(allowed)` |
| `getSpawnPoint()` | L117 | **出生规则**：grace period 内用开局固定点位随机，之后用 `_spawnlogic::getTeamSpawnPoints + getSpawnpoint_NearTeam`（靠近队友、远离敌人） |
| `onNormalDeath()` | L138 | **计分规则**：`_gamescore::giveTeamScoreForObjective(team, 1)`（native 每杀 1 分）；postgame 绝杀标记 |
| `onTimeLimit()` | L150 | 时间到判胜（平局→加时） |

关键数据：`level.gameType`、`level.inGracePeriod`、`game["switchedsides"]`、`game["teamScores"]`、`self.pers["team"]`、`attacker.finalKill`。

### 2.2 `_gamelogic.gsc`（native，2627 行，72 个函数）

- **主入口**：`Callback_StartGameType()`（L1331，由 `_callbacksetup.gsc:10-22` 经 `level.callbackStartGameType` 调用）：`level.isSP = false`（L1348，CoDOL 修复）→ `maps\mp\_load::main()` → 初始化 `game["state"]/["teamScores"]/["strings"]/["colors"]`、阵营表回退（`factionTable.csv` 前 two 行 `taskforce_141`/`shadow_company`，L1375-1394）→ prematch/grace 配置。
- **比赛结束**：`endGame(winner, endReasonText, nukeDetonated)`（L2290）：置 `game["state"]="postgame"`、`level.gameEnded=true`、`level notify("game_ended")`、结算 `game["roundsWonAxis/Allies"]`（L2342-2348，CoDOL 修复 fast_restart 清数组问题）。
- **单人房进场围栏（外部方案 适配）**：
  - `codolHumanEntryReady()`（L453-471）：先查引擎内建 `codol_humanentryready()`，再遍历真实玩家（排除 bot、排除 spectator），要求每人 `player.codolEntryReady` 为真；
  - `waitForHumanEntry()`（L477-481）：`while ( !codolHumanEntryReady() && !level.gameEnded ) wait 0.05;`
  - 接入点：`waitForPlayers()`（L425，L441 调用）与 `prematchPeriod()`（L484，L492 调用），保证**真人尚未完成首次职业/出生流程时，不消耗可见倒计时**。
- **其他规则**：`checkScoreLimit`（L983）、`checkTimeLimit`（L864）、`updateGameEvents`（L265，回合存活/胜负事件）、`gracePeriod`（L525）、`onForfeit`（L29，native 版本对"无人 forfeit"改为挑选第一个非 spectator 玩家为 winner，适配单人房）、`updateWinStats/updateLossStats`（L564/L585）。

提供：**模式状态机（playing/postgame/overtime/halftime）、比分与时间上限判定、回合切换、弃赛、赛前/宽限期**。

### 2.3 `_damage.gsc`（native，2946 行，72 个函数）

- **伤害链**：`Callback_PlayerDamage`（L1836）→ `Callback_PlayerDamage_internal`（L1325，核心护甲/部位/团队伤害/last-stand 判定）→ `finishPlayerDamageWrapper`（L1842）。
- **死亡链**：`Callback_PlayerKilled`（L545）→ `PlayerKilled_internal`（L600）→ 按死因分发：`handleTeamChangeDeath`(L74)/`handleWorldDeath`(L91)/`handleSuicideDeath`(L112)/`handleFriendlyFireDeath`(L136)/`handleNormalDeath`(L261)。
- **击杀计分与连杀**（`handleNormalDeath`，L261-486）：
  - `attacker thread _rank::giveRankXP("kill", ...)`（L302）；war/cha 用平坦 kill 分（L300-301）；
  - 武器经验：`codol_creditWeaponXP`（L310-311）；
  - **连杀推进**（L349-365）：`advancesStreak = (sWeapon != "dogs_mp" && sWeapon != "nuke_mp" && !isKillstreakWeapon(sWeapon) && !codolSuitKill(...) && !_killstreaks::codolRoundKillstreaksClosed())`，通过后 `attacker.pers["cur_kill_streak"]++`（按 lifeId 归属，如 `attacker.ac130LifeId == attacker.pers["deaths"]`）；
  - 爆头判定 `isHeadShot`（L58）；copycat 配装克隆（L330-331）。
- **CoDOL 适配新增**：`codolSuitKill`（L196，护甲/套装击杀归属）、`codolKillstreakMedal`（L210，AC-130/眼镜蛇/迫击炮/导弹无人机/核弹等 killstreak 武器的勋章 callout）、`codolDeathShouldTrace`（L566）。
- 提供：**伤害/死亡的服务器权威入口、击杀计分触发、连杀（killstreak）推进、爆头、last stand（L1956 起）、绝杀镜头（doFinalKillcam，L1117）**。

### 2.4 `_playerlogic.gsc`（native，1761 行，55 个函数，SPDX: AGPL-3.0-or-later）

- **出生生命周期**：`spawnPlayer()`（L525-788）：先 `_class::codol_prepareClass` 校验（失败回职业菜单）→ `level.getSpawnPoint()`（即 war.gsc 的函数指针）或战术插拔点 → `setSpawnVariables()`（L1082）→ 置 `self.maxhealth/self.health`、重置 `killsThisLife/moveSpeedScaler/killStreakScaler` 等（L599-628）→ 生命数记账 `addToAliveCount/removeFromLivesCount`（L630-641）。
- **重生延迟**：`TimeUntilSpawn`（L54）/`TimeUntilWaveSpawn`（L8），native 版把 `_playerrespawndelay` 等改为 `getDvarFloat`（**分数秒适配**，见 L66/L92 diff）。
- **单人房 numlives 修复（外部方案 适配）**：L103-110 注释+代码：`if ( !self.pers["lives"] && ( gameHasStarted() || getGametypeNumLives() ) )`——单人房只有一边有人时 `gameHasStarted()` 为假，原逻辑会让 SD 之类的 numlives 模式在同一回合内无限重生。
- **连接/断开**：`Callback_PlayerConnect`（L1237）、`Callback_PlayerDisconnect`（L1099）、`notifyConnecting`（L1090）。
- **观战/终局**：`spawnSpectator`（L892）、`spawnEndOfGame`（L1037）。
- 提供：**出生/重生调度、波次重生、生命数记账、观战、连接回调**。关键数据：`self.pers["lives"]`、`self.pers["team"]`、`self.hasSpawned`、`self.codolEntryReady`、`level.aliveCount/livesCount`。

### 2.5 `_class.gsc`（native，2211 行，75 个函数）

- **职业表**：`init()`（L16-66）：`level.classMap["class0".."class14"]`、`"custom1".."custom10"`、`"copycat"=-1`；`level.classTableName = "mp/classTable.csv"`。
- **CoDOL164 配装桥**：文件头注释（L1-5）："CoDOL164 stores loadouts in mp/playerdata.def's weaponClasses[] (**twelve character slots with five bags each**), using marketplace item ids rather than IW4's customClasses[].weaponSetups[]. The cac_* accessors below read them through the **native loadout bridge**"。`codol_hasLoadoutClass`（L227）边界从 8 改为 **60**（12 角色 × 5 背包，`weaponClasses[60]`）。
- **关键函数**：`giveLoadout`（L487）、`codol_prepareClass`（L445，append-only 注册校验，拒绝不合格配置）、`cloneLoadout`（L341，copycat 用）、`getClassIndex`（L305，custom 类映射到"当前角色 × 背包"的 profileIndex：`character*5+index`）、`setKillstreaks`（L1759）、`replenishLoadout`（L1886）。
- **连杀奖励全局化**（L145-148 diff）：killstreak 三选一固定从 class0 读取（native164 的奖励菜单权威）。
- 提供：**职业选择、配装校验与发放、近战/剑类、copycat、连杀奖励装载**。

### 2.6 `_room_entry.gsc`（native 独有，70 行，SPDX: AGPL-3.0-or-later）

- `init()`（L5-18）：仅当 `codol_roomSinglePlayerEntry == 1` 且 `g_gametype == "war"` 时生效；包装 `level.callbackPlayerConnect`。
- `onPlayerConnect()`（L20-52）：等原回调完成后，若**全房只有一名玩家**、其未出生、未选职业（L34-42 的多重保护），则 `self maps\mp\gametypes\_menus::menuClass("custom1")`（**L49，自动选 custom1**）——由菜单路径完成真实队伍分配与 spawnClient 分发。
- `recordFirstSpawn()`（L62）记录首次出生日志。
- **注意**：在 native-scripts 树内未检索到 `_room_entry::init()` 的调用点（`_callbacksetup/_load/_utility/mp_dome` 及 gametypes 全部 16 个文件 grep 为空），推断由 worker（`codol_dedrun.exe`）在引擎侧直接调用——此点**未验证**（需引擎二进制分析）。
- 提供：**单人房进场自动化（自动职业+自动出生）**。

### 2.7 辅助脚本速览

| 文件（native 行数） | 关键函数 | 提供的规则 |
|---|---|---|
| `_rank.gsc`（1005 行） | `init`（L6，scoreInfo 表：teamBased kill=100、assist=20；win=1/loss=0.5；capture/defend=300）、`giveRankXP`（L373）、`codolUsesAuthoredScoreEvents`（L129）、`codolGameplayScoreEvent`（L151，**按模式白名单化游戏内得分事件**：sd 只计 kill/assist/plant/defuse/targets_destroyed 等） | XP/得分事件、军衔表、scorePopup |
| `_weapons.gsc`（3135 行，114 函数） | `init`（L28，装备系统初始化：C4/阔剑/胡蝶雷/Scavenger/闪光陷阱/哨戒等）、`dropWeaponForDeath`（L732）、`onWeaponDamage`（L2502）、`updateMoveSpeedScale`（L2945） | 武器生命周期、掉落拾取、装备杀伤 |
| `_codol_bots.gsc`（437 行） | `init`（L5，`codol_botmatch()` 门控 + `loadBotWaypoints("waypoints/"+mapname+"_wp.csv")`）、`maintainBots`（L51，`addTestClient()` 补员）、`enterGame`（L89）、`countermeasure*`（L174-390） | 机器人补员与反制行为 |
| `_tweakables.gsc`（373 行） | `getTweakableDVarValue`（L3）、`getTweakableValue`（L85）、`init`（L315） | dvar 驱动的规则参数（含 healthregentime �点 float 化） |
| `_missions.gsc`（2476 行） | `init`（L22）、`ch_kills`（L682）、`updateChallenges`（L2194） | 挑战/任务（DDL19 表布局：target 7+2n，XP 8+2n） |
| `_objpoints.gsc`（183 行） | `init`（L4）、native 新增 `retireAtGameEnd`（L25） | 目标点 HUD 生命周期 |
| `_codol_postgame.gsc`（560 行，native 独有） | `init`（L5）、`present`（L423）、`podiumActorOrigin`（L534） | Build1649370 战后领奖台（不拥有胜负权威） |

---

## 3. native 与 reference 的关键差异（逐对 diff 实测）

diff 方向统一为 `--- reference +++ native`；"+n/-m" 为 unified diff 中新增/删除行数。

| 文件 | reference 行数 | native 行数 | diff 规模 | 性质 |
|---|---|---|---|---|
| war.gsc | 171 | 170 | +3/-4 | 行为差异（见 §3.1） |
| _gamelogic.gsc | 2405 | 2627 | +2249/-2027 | 大改（缩进重构 + 进场围栏 + 空房 forfeit） |
| _damage.gsc | 2697 | 2946 | +533/-284 | 新增 suit/medal/武器XP 归属 |
| _playerlogic.gsc | 1705 | 1761 | +300/-244 | float 重生延迟 + numlives 单人房修复 + SPDX |
| _class.gsc | 1635 | 2211 | +768/-192 | 60 槽配装、killstreak 全局化、Pick10 弹匣 |
| _weapons.gsc | 2859 | 3135 | +382/-106 | 新装备初始化 + equipmentFamily 泛化 |
| _codol_bots.gsc | 1771 | 437 | +384/-1718 | **完全重写**：脚本路点 bot → 原生命令 AI |
| _rank.gsc | 762 | 1005 | +339/-96 | 得分事件重整 + career rank |
| _missions.gsc | 2450 | 2476 | +352/-326 | DDL19 列布局修正 |
| sd.gsc | 794 | 953 | +265/-106 | 攻防方对调 + 音效预载 |
| dom.gsc | 968 | 1023 | +189/-134 | 时限/分数上限变化 |
| _killcam.gsc | 619 | 717 | +206/-108 | finalKillcam 显式参数 + 日志 |
| _hud_message.gsc | 1329 | 1548 | +368/-149 | 赛后呈现条件化 |
| _menus.gsc | 607 | 677 | +162/-92 | 接入 `_codol_postgame::init` |
| conf.gsc | 234 | 289 | +177/-122 | 注释差异为主 |
| dm.gsc | 100 | 130 | +98/-68 | 缩进差异为主 |
| _healthoverlay.gsc | 222 | 218 | +47/-51 | 新增 healthregenrate |
| _tweakables.gsc | 365 | 373 | +33/-25 | healthregentime 浮点化 |
| _objpoints.gsc | 160 | 183 | +23/-0 | 新增 retireAtGameEnd |
| _playercards.gsc | 54 | 57 | +3/-0 | 新增卡牌边框 |
| _damagefeedback.gsc | 93 | 131 | +54/-16 | bot 命中反馈/kill 图标 |
| _deathicons.gsc | 80 | 74 | +27/-33 | 图标名/清理差异 |
| _callbacksetup.gsc | 251 | 240 | +0/-11 | **native 删除了 reference 的私服玩法钩子**（§3.3） |

### 3.1 war.gsc：与任务书假设相反的证据

- `reference-scripts/.../war.gsc:42`：`registerScoreLimitDvar( level.gameType, 7500, 0, 100000 );`
- `native-scripts/.../war.gsc:42`：`registerScoreLimitDvar( level.gameType, 100, 0, 100000 );`

即 **scorelimit 7500 是 reference 树的值；外部方案 native 树把 TDM 分数上限降为 100，并且把 `onNormalDeath` 的团队加分从 `giveTeamScoreForObjective(team, score)`（score=getScoreInfoValue("kill")=100）改为 `giveTeamScoreForObjective(team, 1)`（每杀 1 分，native L143）**，使"100 杀=100 分=上限"自洽。reference 还有 native 没有的 `registerRoundSwitchDvar(level.gameType, 3, 0, 30)`。任务书中"native 的 7500"表述与镜像证据不符，以镜像为准。

### 3.2 外部方案 为本地单人房做的适配（native 侧实锤清单）

1. **`_room_entry.gsc` 自动选 custom1**（L49）——单人房唯一玩家免菜单直接进场（native 独有文件）。
2. **`_gamelogic.gsc` 的 `codolHumanEntryReady`/`waitForHumanEntry`**（L453/L477）——真人未完成首次职业/出生前不消耗赛前倒计时。
3. **`_playerlogic.gsc` numlives 修复**（L103-110）——单边有人（solo host + AI 对手）时 numlives 模式不再整回合无限重生；同文件把重生延迟 dvar 改为 float 秒。
4. **`_gamelogic.gsc` `onForfeit` 空房改造**（L29-96）——全房弃赛时挑选"第一个非 spectator 玩家"为胜者，而非直接取 `level.players[0]`。
5. **`war.gsc` 计分简化**（每杀 1 分 + 上限 100，§3.1）。
6. **`_class.gsc` 60 槽 CoDOL164 配装**（12 角色 × 5 背包、killstreak 走 class0、Pick10 弹匣数经 `codol_getLoadoutAmmoCount` 精确设置）。
7. **`_objpoints.gsc::retireAtGameEnd`**（L25-46）——终局后 HUD 目标点收敛，防赛后残留。
8. **`sd.gsc` 攻防方对调**（`game["attackers"]="axis"`，L55-60 注释：匹配 factionTable 的 taskforce/opforce 图标）。
9. **`_killcam.gsc` finalKillcam 显式化**（L23-30：新增 `finalKillcam` 参数，普通回放不再拥有回合结束转场）。

### 3.3 一个重要反向差异：reference 树含"私服玩法"，native 树反而收敛

`_callbacksetup.gsc` 的 diff 显示 reference 树（- 侧）包含中文注释的私服娱乐钩子：

```gsc
// 快速恢复被打断（私服玩法）……
maps\mp\gametypes\_codol_bots::codolFastHealInterrupt( iDamage );     // reference 有，native 删除
// 机器人垃圾话（私服娱乐）……
maps\mp\gametypes\_codol_bots::codolTrashTalk( self, eAttacker );      // reference 有，native 删除
// 连杀通报……
maps\mp\gametypes\_codol_bots::codolKillNotify( self, eAttacker );     // reference 有，native 删除
// 快速恢复（私服玩法）：击杀后 1 秒回满血……
maps\mp\gametypes\_codol_bots::codolFastHeal( self, eAttacker );       // reference 有，native 删除
```

同理，reference 的 `_codol_bots.gsc`（1771 行）是脚本路点 bot + trainer + equiptest/perktest/ridetest 的集合，而 native（437 行）是围绕 `addTestClient()` + 原生导航命令的精简重写。**这意味着 reference 树并非"纯净原版"，而是一个已含私服改动的第三方运行时存档；比对"原始 IW4 语义"时应注意这一点。**

---

## 4. 复用分级 A/B/C

**先明确事实：`CODOLCombatServer.exe` 是 C# 独立服，不执行 GSC。任何"把 .gsc 拖进服务器目录"的方案都不会产生游戏逻辑；GSC 只有两条出路——移植到 C#，或引入一个 GSC VM（工作量与风险另评）。**

### A 级：可直接部署/直接读取（无需执行）

| 对象 | 证据 | 用途 |
|---|---|---|
| `native/manifest.json`、`native/native-scripts.files.json`、`native/reference-scripts.files.json`、`content/script-composition.json`、`LOCAL-RUNTIME.json`、`platform-manifest.json` | 纯 JSON 清单，含 path/bytes/sha256、build_id 1649370、`bot_headshot_override164`、`variable_tick164`（manifest.json:21-22）、`"experimental_1649370": true`（content/native.json:4） | 文件完整性校验、1649370 兼容性证据链、部署清单生成 |
| 规则参数表：war.gsc dvar 块（L40-47）、`_rank.gsc::init` scoreInfo 表（L38-59）、`_tweakables.gsc` dvar 表、`_class.gsc::init` classMap（L18-45）、`_codol_offline_policy.gsc`（35 行，XP 常量表） | 纯数据，直接抄成 C# 配置 | MatchRules/XP 配置 |
| `war.txt`（`"MPUI_WAR" team`）、`_gametypes.txt`（`war`） | 模式注册元数据 | 模式注册表 |

1649370 兼容证据汇总：`manifest.json:21-22`（bot_headshot_override164/variable_tick164）、`content/native.json:4`（experimental_1649370）、`LOCAL-RUNTIME.json:4`（build_id 1649370）、`_class.gsc` 头注释（CoDOL164 / weaponClasses[60]）、`_codol_postgame.gsc:1`（"Build1649370 original card page"）、`_weapon_deathfx.gsc:2`（"Build 1649370 authored"）。**注意：`content/lobby.json` 等处混用 build 1604220 与 1649370 配置（native.json:17-60），复用时须逐条确认目标 build。**

### B 级：需移植到 C#（或引擎 GSC VM）

| 优先 | 模块 | 源文件 | 移植要点 |
|---|---|---|---|
| P0 | 击杀/死亡链 | `_damage.gsc`（handleNormalDeath L261、Callback_PlayerKilled L545、PlayerKilled_internal L600） | 死因分类、击杀记分触发、连杀推进、爆头、TK/自杀 |
| P0 | 计分 | `_rank.gsc`（giveRankXP L373、codolGameplayScoreEvent L151）+ reference `_gamescore.gsc`（giveTeamScoreForObjective） | scoreInfo 表 + 按模式白名单的游戏分 |
| P0 | 出生 | `war.gsc::getSpawnPoint`(L117) + reference `_spawnlogic.gsc`（2040 行） | NearTeam/Random 算法、grace period 固定点 |
| P0 | 模式状态机 | `_gamelogic.gsc`（Callback_StartGameType L1331、endGame L2290、checkScoreLimit L983） | playing/postgame/overtime、回合切换 |
| P1 | 连杀奖励 | `_damage.gsc` L349-486（streak 推进）+ `maps/mp/killstreaks/_killstreaks.gsc`（树内存在，未深读） | killStreakSpecialCaseWeapons、lifeId 归属 |
| P1 | 机器人 | `_codol_bots.gsc` + `_codol_botobj.gsc`（2285 行） | 补员循环、countermeasure、路点 |
| P1 | 职业/配装 | `_class.gsc`（giveLoadout L487、codol_prepareClass L445） | 60 槽模型；`codol_getLoadout*` 桥需在 C# 侧重写为玩家配档读取 |
| P2 | 挑战/任务 | `_missions.gsc` | DDL19 布局 |
| P2 | 战后/表现 | `_codol_postgame.gsc`、`_killcam.gsc`、`_objpoints.gsc` | 领奖台、回放、目标点 |

### C 级：只能参考（不可直接复用/不可分发）

1. **引擎内建 `codol_*` 函数族**（§1.4）：行为由 `codol_dedrun.exe` 实现，源码不在镜像内；只能作为接口契约参考（未验证其内部实现）。
2. **Zone/资产链**：animtrees（`fxanim_props.atr`）、shader、音效别名、`mp_*_fx.gsc` 的 FX/Art 加载链——依赖客户端资产，服务端只能参考其加载顺序。
3. **reference-scripts 整体**：rights_class 为 `third-party-runtime-original`，只能作为语义对照，不可修改后随服分发（§6）。
4. **per-map 脚本的资源部分**：如 `mp_dome.gsc`（12 行：`mp_dome_fx::main()` → `createfx` → `createart` → `_load::main()`），资源名硬编码，只能参考其"动态按 mapname 分发"的结构。

---

## 5. 最小可行顺序（P0 路线）与对接点

### 5.1 建议实施顺序（5 步）

| 步 | 文件/函数 | 交付物（C# 侧） |
|---|---|---|
| 1 | `_tweakables.gsc` + `war.gsc` dvar 块 + `_rank.gsc::init` scoreInfo 表 | `MatchRules` 配置类（分数上限 100/时限 10min/kill=100 等） |
| 2 | `_rank.gsc::codolGameplayScoreEvent`（L151）+ reference `_gamescore` | `IScoreService`：玩家分/团队分、按模式事件白名单 |
| 3 | `_damage.gsc::handleNormalDeath`（L261）+ `war.gsc::onNormalDeath`（L138） | `KillContext` 结算管线：死因分类 → 计分 → 连杀推进（`cur_kill_streak`）→ XP |
| 4 | `war.gsc::getSpawnPoint` + reference `_spawnlogic` | `SpawnSelector`：出生点选择（grace 固定点 / NearTeam） |
| 5 | `_gamelogic.gsc`（prematchPeriod L484 / gracePeriod L525 / endGame L2290） | `MatchController` 状态机：waiting→playing→postgame，含单人进场围栏语义 |

### 5.2 与 C# GameWorld / ClientLogic 的对接点

- **GameWorld（128Hz 帧循环）**：承接 `_gamelogic` 的定时器语义（`checkTimeLimit` 每帧推进、`gameTimer` L1922）；伤害入口挂在现有实体碰撞/射线判定之后（当前 GameWorld 只有运动学积分，弹道判定补齐后从 `Callback_PlayerDamage` 的参数签名——inflictor/attacker/damage/dFlags/meansOfDeath/weapon/point/dir/hitLoc/timeOffset——接收结果）。
- **ClientLogic**：对应 `Callback_PlayerConnect`（L1237）/`menuClass` 路径：连接 → 职业选择（custom1..custom10 → 60 槽 profileIndex）→ `codolEntryReady` fence（单人房围栏的 C# 等价物）→ spawnClient。
- **数据结构映射**：GSC `level.*` → 服务器全局 MatchState；`game["state"]/["teamScores"]` → 持久化 MatchVariables（注意 native 在 L2335-2341 的教训：**fast_restart 会丢数组、保留 primitive**，C# 侧应显式做回合间迁移）；`self.pers["team"/"lives"/"cur_kill_streak"]` → PlayerPersistentState。
- **网络层**：`registerScoreLimitDvar` 等需要 dvar 广播通道；`setDvar/makeDvarServerInfo`（L1362-1369）的语义在 C# 中对应为服务器权威配置下发。

### 5.3 动态地图（不写死地图）下的 per-map 脚本选择

- 模式：per-map 脚本样板极薄（`mp_dome.gsc` 仅 12 行，加载 `<map>_fx` → `createfx/<map>_fx` → `createart/<map>_art` → `_load::main()`），**出生与模式规则全部来自 gametype 层 + 地图实体（`mp_tdm_spawn*` 等 classname）**，因此 C# 服可以做到：以 mapname 参数化选择 `mp_<map>.gsc` 样板（仅取 FX/Art 名），出生点改为运行时从地图 BSP/实体导出的 spawn 数组读取（等价 `_spawnlogic::addSpawnPoints`）。
- 每张地图的差异点只有：FX/Art 资源名、出生实体名、（SD 的）炸弹点位。`_codol_bots.gsc:12` 的 `loadBotWaypoints("waypoints/"+getDvar("mapname")+"_wp.csv")` 证明路点也是 per-map 数据文件驱动的，可平移为 C# 的按 mapname 加载路点表。

---

## 6. 许可证分析

### 6.1 三层许可结构（镜像内证据）

| 层 | 文件 | 内容 |
|---|---|---|
| 项目层 | `native/PROJECT-LICENSE.txt` | "CODOL Ember 非商业研究交流许可 1.0"，SPDX：`LicenseRef-CODOL-Ember-NonCommercial-1.0`。第 3 条**全面禁止商业目的与盈利**（含付费部署/托管/整合进商业产品/广告变现），第 4 条明确不授予商业客户端、地图、模型、商标、第三方代码的权利 |
| AGPL 层 | `native/LICENSE.md`（661 行） | GNU AGPL v3 全文。脚本内以 `// SPDX-License-Identifier: AGPL-3.0-or-later` 标注 |
| 第三方层 | `native/manifest.json` rights_class + `copying.md`/`Copyright.md` | reference-scripts.zip 标注 `unmodified-retained-runtime-script-archive` / exclusion `third-party-runtime-original`；`codol_dedrun.exe` 标注 `mixed-project-and-retained-source-built-native-worker` |

### 6.2 SPDX 标注实测

- 镜像内全文检索到带 `SPDX-License-Identifier` 头的文件至少包括：`maps/mp/gametypes/_playerlogic.gsc`（L1）、`_room_entry.gsc`（L4）、`_weapon_deathfx.gsc`（L1）、`maps/mp/mp_overwatch_sh.gsc`（L1），均为 AGPL-3.0-or-later。
- 任务书所述"**65 个 AGPL SPDX 文件**"：本次用工作区全文检索（分目录扫描 native-scripts 全部子树）只命中上述 4 个；65 的总数**未能在镜像内复核**，可能包含镜像外 外部方案 项目仓库中的文件，标注为**未验证**。
- `_codol_postgame.gsc`、`_class.gsc`、`_missions.gsc` 等文件有 PROVENANCE/适配说明头但无 SPDX 行。

### 6.3 分发结论

| 内容 | 能否随 C# 服分发 |
|---|---|
| 外部方案 原创脚本（含 `_room_entry.gsc`、`_weapon_deathfx.gsc`、`_playerlogic.gsc` 等 AGPL+项目双许可文件） | 受非商业 1.0 约束：**非商业研究交流可分发（须保留作者、来源、许可全文、修改说明），任何商业运营（含收费托管/代安装/广告变现）被第 3 条禁止**；AGPL 文件的衍生代码还须遵守 AGPL-3.0（网络服务需提供对应源码） |
| reference-scripts（1341 文件，CODOL 第三方运行时原始档） | `third-party-runtime-original`：**只能研究/对照，不可修改后随服分发**；其再分发权利由第三方原许可决定，镜像未附可再分发的授权证据 |
| CODOL 客户端、地图、模型、Zone、商标 | PROJECT-LICENSE 第 4 条不授予任何权利；`platform-manifest.json:19` 的 `commercial_resources_included: true` 仅指随附授权凭据，**不等于可再分发授权** |
| 从脚本"翻译"到 C# 的规则逻辑 | 规则参数与算法思想可参考；若构成对 AGPL 文件的衍生作品，C# 侧对应模块亦受 AGPL 传染，且整体仍受非商业条款约束——**商业化需另行取得权利人授权** |

---

## 7. 结论

1. **两树关系**：reference-scripts（1341 文件）= 第三方运行时原始档（含私服改动，非纯净原版）；native-scripts（700 文件）= 外部方案 worker 实际装载的项目改造版，运行时以 reference 为基底、144 个同路径文件被 native 覆盖。
2. **war.gsc 跑不起来**：native 树 MP 路径缺 `_globallogic/_spawnlogic/_gameobjects/_gamescore/_hud_util/_hostmigration`，且依赖 `codol_*` 引擎内建（worker exe 提供）；再叠加 C# 服不执行 GSC——**"只拷 native-scripts"在三条路径上都不成立**。
3. **差异方向勘误**：scorelimit 7500 在 reference 树；native 树是 100 分上限 + 每杀 1 分。外部方案 的真实单人房适配是：`_room_entry` 自动 custom1、`_gamelogic` 进场围栏、`_playerlogic` numlives/浮点重生修复、空房 forfeit、60 槽配装等。
4. **复用路径**：没有 A 级"直接部署"的游戏逻辑；P0 四件套（damage kill chain、score、spawn、gamelogic 状态机）必须移植到 C#，`_room_entry/_gamelogic` 的进场围栏语义应一并在 `ClientLogic` 中保留。
5. **许可证红线**：非商业 1.0 + AGPL + 第三方原始档三层约束；reference 树与 CODOL 商业资产只能研究，不能随服分发；商业化运营前须解决授权问题。

*报告完。所有行号、diff 统计、SPDX 检索结果均来自本工作区实读；未能核验处已逐条标注"未验证"。*
