# IW4X 方法落地设计包（研端 GLM-5.3）

> 目标：把 IW4X 方式落到 `CODOL_DEDICATED_319_20261130`（codol_dedi 引擎宿主）：地址簿/hook 调 SV/CL/GSC/netchan，C# 只做协议外壳/编排。
> 生成：端砚（inkstone）headless，模型 `GLM-5.3`；四个聚焦任务全部完成。
> 状态：**设计稿，未改任何源码、未拉起**。所有 CODOL RVA/偏移/尾节数字必须按实际镜像复核；研端标“未验证”的不得当事实。

## 文档

| # | 文档 | 体积 | 内容 |
|---|---|---:|---|
| 1 | [01_IW4X地址簿落地设计.md](01_IW4X地址簿落地设计.md) | 13,667 B | 函数/全局地址簿表、`ol_iw4x_addr.h` 骨架、调用约定、P0 最小闭包 |
| 2 | [02_IW4X生命周期落地设计.md](02_IW4X生命周期落地设计.md) | 8,784 B | codol_dedi 现状、IW4X 生命周期对照、差距表、patch 顺序、验收锚点 |
| 3 | [03_IW4X网络宿主落地设计.md](03_IW4X网络宿主落地设计.md) | 11,897 B | NAT/DTLS/KX/OOB/netchan/usercmd/snapshot 分层、线程模型、P0 代码骨架、测试 |
| 4 | [04_IW4X方法补丁计划.md](04_IW4X方法补丁计划.md) | 8,452 B | 新增/修改文件、伪 diff、尾节预算、拆 DLL/外部进程方案、测试矩阵、工时 |

## 主对话核验/注意事项

- 研端在任务中报告 `netchan.c/transport.c/usercmd.c` 等部分文件“读取被拒”，相关结论已由它标“未验证”；落地前必须由主对话用绝对路径复核这些文件。
- 地址簿表中的 IW4X VA 是**参考形状**，不是 CODOL 319 地址；任何 `0x...` 进入代码前必须有 319 镜像的字节/反汇编依据。
- 尾节预算：研端称当前 tail≈0x97000、余量≈4KB；该数字需以 `build/` 实际 merge 输出为准，不能直接作为结论。
- P0 建议顺序：先地址簿/生命周期（零行为变化），再网络宿主；网络默认关（`OL_NET=0`），避免影响现有 29/29 无头回归。
- 与 外部方案 的分工不变：IW4X 负责“怎么跑”（地址簿/生命周期/SV-CL/zone 骨架），外部方案 负责“跑什么”（进场/出生/计分/技能/连杀语义 + 数据目录）。

## 下一步（待授权）

按 04 的 P0：
1. 建 `ol_iw4x_addr.h/.c`，把散落 RVA 收敛为唯一出处 + 启动期字节校验；
2. 回收 firingrange 武器表等大表到堆，腾尾节空间；
3. `CMakeLists.txt` 接线，构建+29/29 回归；
4. 再开 `ol_net_host`（UDP 28960）P1。

本轮未改源码、未拉起。
---

## P0 开工进展（2026-12-13 22:35）

研端已产出并落地第一批代码，全部在**工作副本**，原 `CODOL_DEDICATED_319_20261130` 未改：

- 工作副本：`D:\BaiduNetdiskDownload\使命召唤OL\_IW4X_METHOD_WORK_20261213`
- 新增：`src/ol_iw4x_addr.h`、`src/ol_iw4x_addr.c`
- 接线：`CMakeLists.txt` 加入 `src/ol_iw4x_addr.c`；`ol_probe.c` 启动时调用 `ol_addrbook_init()`；
  `main.c` 新增 `--addrtest`（只验地址簿，不执行引擎代码）
- 源码修正：`SV_Object` 字面量改为 `0x0C7341D8u`，optional prologue mismatch 不再误判为 required 缺失

### 实测结果

| 项 | 结果 |
|---|---|
| `tools\build.ps1 -NoRun` | `BUILD_AND_MERGE_OK` |
| 合并后 tail | `vsize=0x96000`（上限 0x98000，余 0x2000） |
| `build\bin\codol_dedi.exe` | 241,618,944 B |
| `codol_dedi --selfcheck` | `SELFCHECK OK` |
| `codol_dedi --bootcheck` | `static entry-chain check: OK` |
| `codol_dedi --addrtest` | `addrbook missing=0 selftest=0` |
| `tools\run_regression.ps1` | **total=30 failed=0**（22s 全量；前一轮 5s 短跑 2 项 timing fail，已由全量排除） |

### 尚未做

- `ol_net_host`（UDP 28960）尚未开始；
- 任何真实游戏客户端拉起。

下一步按 04 的 P1：`ol_net_host` 核心（OOB/数据帧/8B 前缀/mask=0）+ 离线字节复放，再跑 30/30。

---

## P1 开工进展（2026-12-13 23:10）

研端继续产出 P1 第一批网络宿主骨架，已落到同一工作副本：

- 新增：`src/ol_net_host.h`、`src/ol_net_host.c`
- 接线：`CMakeLists.txt` 加入 `src/ol_net_host.c` + `ws2_32` 链接；`main.c` 新增 `--nettest`
- 范围：plain OOB（getchallenge/connect/heartbeat/stats）+ 8B 前缀数据帧 + `ol_usercmd_parse` 回调；
  **不含 NAT/DTLS/KX**，真实客户端接入前必须接 `CODOL_SERVER_319` 的握手/加密层
- 源码修正：`\xFF` 与后续十六进制字符（`c`/`h`）冲突，字符串拆成相邻字面量

### 实测

| 项 | 结果 |
|---|---|
| `tools\build.ps1 -NoRun` | `BUILD_AND_MERGE_OK` |
| 合并后 tail | `vsize=0x97000`（上限 0x98000，余 0x1000） |
| `codol_dedi --nettest` | `nettest PASS` |
| `codol_dedi --addrtest` | `addrbook missing=0 selftest=0` |
| `codol_dedi --selfcheck` | `SELFCHECK OK` |
| `tools\run_regression.ps1` | **total=30 failed=0**（22s 全量，P1 网络骨架接入后复跑） |

### 尚未做

- NAT/DTLS/KX（真实客户端握手必需）；
- 真实客户端 stage 1-6 / 快照 ack；
- 与 `SV_ClientThink` 的引擎线程接线（当前 nettest 只验回环）。

下一步：把 `ol_net_host` 的 OOB/数据帧回调接到 `ol_probe.c` 的 live tick，并引入 319 的 NAT/DTLS/KX 层；尾节只剩 0x1000，需先做空间回收。

---

## P1b 进展（2026-12-21）：空间回收 + 319 握手/加密层 + live 接线

### 1) 尾节空间回收（第二批堆化）

原 tail `0x97000`（余 0x1000）。把静态 .bss 大表改 `VirtualAlloc` 堆分配：

| 符号 | 原大小 | 位置 |
|---|---:|---|
| `g_live` (`ol_server_t`) | 3308 B | ol_probe.c |
| `g_live_cmds` (`ol_ucmd_list_t`) | 2056 B | ol_probe.c |
| `g_live_cmds2` | 2056 B | ol_probe.c |
| `g_live_pm` / `g_live_pm2` | 2×304 B | ol_probe.c |
| `g_spawns[64]` | 1280 B | ol_probe.c |
| `g_world_vec[0x400]` | 1024 B | ol_probe.c |
| `stub_tech/techset/holder` | ~1.4 KB | ol_probe.c |
| `g_mat_stub_holder/techset/mat` | ~1.1 KB | ol_probe.c |
| `snap_cur[8]/snap_eq[8]/snap_first[8]` | ~1.9 KB | ol_probe.c |
| `sxyz/syaw[64]` | 1 KB | ol_probe.c |
| `g_spawn_xyz/yaw[64]` | 1 KB | ol_game.c |
| `s`/`cmds[64]` (server selftest) | ~5.3 KB | ol_server.c |
| `g_cs_seen[256]` | 1 KB | ol_iat.c |
| `g_clients` FAT/baseline | ~34 KB→堆 | ol_net_host.c |

编译选项加 `/GL` + `/LTCG`（链接期代码生成，缩 .text ~2KB）。
实测：tail `0x97000 → 0x93000`（余 0x5000）；加 319 crypto/battle + net 升级后
回落到 **0x97000**（余 0x1000）。

### 2) 新增：`ol_battle_host.h/.c`（319 外层协议）

- 复制 `CODOL_SERVER_319_20261021/src/crypto/{sha1,aes128,p224}.c` →
  `ol_sha1.c` / `ol_aes128.c` / `ol_p224.c`（算法本体逐字节冻结）；
- 新写 `ol_battle_host.h/.c`：NAT 29B、DTLS init 16B→cookie 38B、KX 219B→114B ack
  （P-224 ECDH）、数据帧 `06 02 <tag> <seq> <hmac8> <len> <cipher>`；
  `ol_battle_selftest()` 离线验证 NAT/init/KX/数据帧双向/篡改拒绝/type-7；
- `main.c` 新增 `--battletest`（不执行引擎代码）。

### 3) `ol_net_host.h/.c` 升级为完整协议栈

- 握手/加密层套 `ol_battle_host`；明文层实现 OOB 文本命令
  （getchallenge→`challengeResponse 1`；connect→connectResponse+200ms 排 gamestate；
  heartbeat；stats→statResponse；gamestateupdate N；cancelConnect）与
  netchan 上行帧（13B 头、掩码 `(ack^1^serverId)&0xFF`、FAT 10B 头 stride 1154 重组、
  `ol_usercmd_parse` 解码 + 回调 + baseline 记录）。
- 下行：`ol_net_send_snapshot` 4B seq 前缀 + `(seq^1)&0xFF` 掩码（混入可靠命令）→
  `ol_battle_build_data` 加密；`ol_net_set_gamestate` 下发 gamestate（每 2s 重发到
  gamestateupdate，≤20 次）。
- `ol_net_selftest` 扩为整链：init→cookie→KX→加密 getchallenge/connect→
  快照→netchan usercmd 回调。

### 4) `ol_probe.c` live 接线（`OL_NET=1` 开）

- `ol_live_start` 末尾 `ol_net_start_host()`：绑定 UDP（`OL_NET_PORT`，默认 28960）、
  加载 gamestate（`OL_NET_GAMESTATE` 或默认路径）；
- `mark_probe_id` 在 `0x77FA04` 服务槽调 `ol_net_poll(GetTickCount())`；
- `ol_live_step`：有网络 usercmd 用网络命令；有真实 peer 但无新命令时发**零 hold 命令**，
  不回退回放流；
- 快照块：`ol_net_client_can_snap(ci)` 时 `ol_net_send_snapshot`（gamestate 发出后才发）。

### 5) 本机回环实测（真实 UDP，无真实客户端）

用 `tools/net_loopback_client.py`（Python，复用 REF 的 P-224/AES 实现）对
`codol_dedi --probe` 的 28960 走全链：

```
NAT 29B -> type 12 echo            ok
DTLS init -> 38B cookie            ok
KX -> 114B ack                     ok
encrypted getchallenge             ok  (challengeResponse 1)
encrypted connect                  ok  (connectResponse)
gamestate type-3 (netchanSeq=1)    ok
type-0 snapshot (netchanSeq=2, 88B) ok
RESULT ok=12 fail=0 PASS
```

（修了两处：服务端 challengeResponse 改回 `1` 以匹配客户端掩码
`(seq^1)&0xFF`；快照门控 `ol_net_client_can_snap` 让 gamestate 先于快照。）

### 6) 实测汇总（最终产物）

| 项 | 结果 |
|---|---|
| `tools\build.ps1 -NoRun` | `BUILD_AND_MERGE_OK` |
| 合并后 tail | `vsize=0x97000`（上限 0x98000，余 0x1000） |
| `codol_dedi --battletest` | `PASS (0 failures)` |
| `codol_dedi --nettest` | `PASS`（含整链加密） |
| `codol_dedi --addrtest` | `addrbook missing=0 selftest=0` |
| `codol_dedi --selfcheck` | `SELFCHECK OK` |
| 回环实测 | `ok=12 fail=0 PASS` |
| `tools\run_regression.ps1` | 30/30 PASS（P1b 接线后复跑） |

### 尚未做

- 真实 CODOL 客户端接入（stage 1-6、快照 ack、位置/射击）；
- `SV_ClientThink` 引擎线程接线（当前 usercmd 只进宿主 `ol_server_t`）；
- 快照实体段与 clientInfo（`OL_SNAP_ENTS` / clientinfo 开关待实机验证）。
