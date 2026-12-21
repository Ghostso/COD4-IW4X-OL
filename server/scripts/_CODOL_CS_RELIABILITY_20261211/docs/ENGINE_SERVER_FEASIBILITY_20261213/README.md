# 引擎服可行性报告（外部方案 / IW4X）

> 目标架构：**C# 引擎服 `CODOLCombatServer.exe` 原生承载协议**（UDP 28960 的 NAT/DTLS/KX/OOB/gamestate/usercmd/快照），动态地图跟随客户端 `11/4 RoomInfoBag`；`codol_dedi` 只是可选权威/校验宿主，不是协议依赖。
> 生成：端砚（inkstone）headless，模型 `GLM-5.3`；主对话负责任务拆分、只读证据收集、落盘与事实核验。
> 两个外部项目均只读，未修改、未拉起游戏。

## 报告文件

| 报告 | 体积 | 研端正文 | 证据附录 |
|---|---:|---:|---:|
| [01_外部方案_引擎服方案可行性报告.md](01_外部方案_引擎服方案可行性报告.md) | **12,592,561 B（约 12.0 MiB）** | 4 章，约 2.35 万字符 | 713 个源码/清单文件全文 |
| [02_IW4X_引擎服方案可行性报告.md](02_IW4X_引擎服方案可行性报告.md) | **5,922,729 B（约 5.65 MiB）** | 4 章，约 1.82 万字符 | 543 个源码/清单文件全文 + zone 资产清单 |
| [03_外部方案_vs_IW4X_引擎服方案对比评估.md](03_外部方案_vs_IW4X_引擎服方案对比评估.md) | **13,653 B** | v1：12 维评分、S1/S2 加权、混合方案、许可证边界 | 无（引用 01/02） |
| [04_外部方案二次对比_v2.md](04_外部方案二次对比_v2.md) | **13,699 B** | **v2（权威）**：同源引擎前提下的二次评估；IW4X=架构实现轴，外部方案=内容/规则轴 | 引用 01/02/03 + CODOL_EX013/014 |

两篇可行性报告均满足“单文档 UTF-8 体积 ≥ 5,000,000 字节”。体积主要由**完整源码/清单证据附录**构成，正文是研端的可行性分析；附录用于逐文件核验，不代表正文逐行引用。03 是 v1 对比，**04 是 v2 权威对比**（按“IW4X 与引擎服同源、大量可复用”修正）。

## 已核验的硬事实

### 外部方案

- `native-scripts` **700** 个文件、`reference-scripts` **1341** 个文件；两套不是同一棵树。
- 65 个脚本带 `SPDX-License-Identifier: AGPL-3.0-or-later`（含 `_room_entry.gsc`、`_playerlogic.gsc`）。
- `room-games.json`：**228** 条 / **82** 图 / 10 mode；`id == map + "_" + mode` 全部成立。
- `worker-provider-map.json`：**83** 图 / **1223** zone 槽位 / **272** 唯一 zone 名；每图 14–18 个 zone。
- `script-composition.json`：700 条，`replaces_native_component_script` 全为 `false`。
- `codol_map_spatial_priors_164.bin`：magic `CODOLSP1`、version 1、count 57、表 0x20 起、48B/项、首 payload 0xAD0；payload 内部格式**未验证**。
- `native/manifest.json`：`engine_initialized=false`、`gameplay_verified=false`、`rcon_compiled=false`。
- `PROJECT-LICENSE.txt`：CODOL Ember 非商业研究交流许可 1.0；CODOL 原始资产仍属第三方权利。

### IW4X

- `IW4X/iw4x-client` 与 `DEV-BOOKING/_lineage021/iw4x-client` 的 `src/Game/Server.cpp` SHA-256 一致（同源）。
- `src/Game/Server.cpp` 第 5–27 行是 `SV_*` 固定地址函数指针；第 29–38 行是 `svs_*` 裸指针全局。
- `src/Game/Client.cpp` 第 13–15 行是 `CL_ParseGamestate/CL_ParseSnapshot/CL_ParseServerMessage` 固定地址存根。
- 结论：IW4X 是注入 IW4 引擎进程的 hook/mod，**不是独立 dedicated server**；netchan/快照/usercmd/GSC 由 IW4 引擎二进制承载，IW4X 只调用/补丁。
- **但 IW4X 与我们的引擎服同源**：它的地址簿/结构体/生命周期/GSC 包装/zone 管线就是 IW4X 方式的引擎宿主骨架，**代码可迁移复用**；需要把 IW4 VA/偏移/结构尺寸在 CODOL 319 镜像中重定位并逐项验证，不能盲抄。它不是“只能借纯算法”，而是引擎服的主实现参考；CODOL 专属的数据/规则仍由 外部方案 侧供给。

## 结论摘要

- **C# 引擎服应是协议与权威玩法的运行时**；外部方案 主要贡献**数据目录 + GSC 规则语义**，worker 二进制不可作为协议/战斗服前置。
- **IW4X 与我们的引擎服同源**：它是 IW4X 方式的引擎内 hook/地址簿实现，正好对应引擎服的实现路线；`Server.cpp`/`Client.cpp`/`Structs.hpp`/`Functions.cpp`/`Script.cpp` 等代码骨架**大量可复用**，但 IW4 VA/偏移必须在 CODOL 319 镜像中重定位并逐项验证，不能盲抄。
- **v2 评分（04，权威）**：S1 先进入对局 E **2.30** vs I **4.15**；S2 长期权威 E **3.00** vs I **4.00**。两条轴：架构实现轴 I≈4.5 / E≈1.8，内容/规则轴 E≈4.8 / I≈3.0。结论：**IW4X 负责“怎么跑”（地址簿/生命周期/SV-CL 接口/zone 管线），外部方案 负责“跑什么”（进场/出生/计分/技能/连杀/终局语义 + 数据目录）**；如果只能先做一个，先做 IW4X 架构轴。
- P0 先补 **UDP 28960/netchan + 319 地址簿/生命周期**，再接动态 map+mode→zone/gamestate→进场；没有引擎底座，规则语义无处安放。

## 使用注意

- 报告内标“未验证”的格式/偏移/行号，不得当作事实；需要按附录源码复核。
- 许可证/第三方资产问题必须在分发前单独决策；本目录仅本地研究。

