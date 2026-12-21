# CODOL 3.19 专用服宿主（codol_dedi）

> 接手必读：[HANDOFF_FOR_NEXT_AGENT.md](HANDOFF_FOR_NEXT_AGENT.md)（当前状态、构建/运行命令、
> 地址约定、坑、下一步）。按日期的变更汇总与速查见 [CHANGELOG.md](CHANGELOG.md)。
> 本轮进展与证据见 `analysis/headless_bringup_20261203/` 与 `build/regress/`。

目标：像 IW4x 的 `iw4x-server` 一样，**一个自带引擎的独立 EXE**，双击只起控制台服务端，
不经过原版启动链（TCLS / WeGame / IIPS / TP3 / ACE 全部不参与），也不进入游戏。

当前产物：

```
build\bin\codol_dedi.exe   241,610,752 B（引擎镜像 + 宿主，当前构建）
build\Release\codol_dedi.exe            宿主独立产物（合并前）
```

## 1. 它是什么

- **一个 PE32 镜像，ImageBase = 0x00400000**
- 前 7 个节就是 3.19 引擎镜像本身（`.tp3`×6 + `.tvm0`×1），节布局与运行期逐字节一致
- 我们的宿主代码放在最后一节 `.tp3` 的尾部（RVA 0xE600000），入口点指向它
- 引擎的导入目录被丢弃；宿主的导入表被搬到尾部节
- 引擎的 TLS 目录被**恢复**（Com_Init_Try_Block 硬读 TLS slot 0），宿主按需补齐
- 没有 `.reloc`，`DYNAMICBASE` 已清除：镜像必须落在 0x400000，这也正是引擎的硬要求

```
codol_dedi.exe  @ 0x400000
├─ .tp3   0x00001000  引擎代码（9.07 MB，来自 image_best.bin）
├─ .tp3   0x008A8000  .rdata / 字符串与表（源 EXE 明文节）
├─ .tp3   0x00A16000  230 MB 数据段（磁盘只有 401 KB，其余按需提交）
├─ .tp3   0x0E5C8000  小数据节
├─ .tp3   0x0E5C9000  资源节
├─ .tvm0  0x0E5D3000  VM 代码（运行期解出的 16 KB）
├─ .tp3   0x0E5D7000  尾节：原 0x6000 字节 + 宿主代码（0xE600000 起）
└─ 入口  0x0E601F8D   我们的 ol_start → mainCRTStartup → main
```

## 2. 为什么是这种结构（两个实测结论）

### 2.1 运行时映射行不通

引擎镜像没有重定位表，必须落在 0x400000。但 **PE 加载器在任何用户态入口之前就创建了进程堆**，
堆会优先占住 0x400000；自定义入口点、`/ENTRY`、AppCompat 清单、提前 `VirtualAlloc` 全部无效
（实测：`VirtualAlloc(0x400000)` 返回 487）。

⇒ 唯一可行的是让**加载器自己**把这 241 MB 当作镜像的一部分映射，堆自然排到镜像之后。

### 2.2 加载器不接受"新增节"

把宿主作为第 8 个节加入（无论 VA 放在 0xE600000、0xE661000 还是别处）一律
`CreateProcess` 返回 **193 (ERROR_BAD_EXE_FORMAT)**；而原始 7 节镜像加载正常。
二分验证脚本见 `tools/bisect2.py`。

⇒ 宿主不新增节，而是塞进最后一节 `.tp3` 的尾部。该节 VirtualSize 0x82000
（0xE5D7000..0xE659000），原本只有 0x6000 字节 raw，尾部 0x7C000 字节本就是零填充区，
正好容纳宿主代码。合并时只扩展 RawSize 并把宿主各节数据写到对应偏移，**虚拟地址完全不变**。

## 3. 引擎镜像的来源

`engine_319_clean.bin`（`tools/make_engine_image.py` 生成）：

| 节 | 来源 | 依据 |
|---|---|---|
| sec0 引擎代码 | `RE_319_COPY_20261115\live\image_best.bin` | 与运行期转储 sec0 比对 2201/2214 页一致，13 页差异全是运行期补丁页 |
| sec1/2/3/4/6 | `COD OL\codoMP_client_shipRetail.exe` | 这些节在源 EXE 中是明文，与运行期一致率 99.4%–100% |
| sec5 `.tvm0` | 运行期转储 | 磁盘版是压缩态（仅 6% 匹配），运行期是解出的 16 KB |

源 EXE 的 sec0 是打包态（虚拟 9.07 MB / 磁盘 5.8 MB），纯静态还原需要 TP3 的 `.tvm0` 解包器；
本方案不触碰它，直接使用已验证的解包结果。

## 4. 构建与回归

```powershell
cmd /c tools\rebuild.cmd
# -> build\Release\codol_dedi.exe -> merge -> build\bin\codol_dedi.exe
# -> 打印 BUILD_AND_MERGE_OK / tail section vsize（必须 <= 0x98000）

powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_regression.ps1
# -> 23 项（8 组自测 + 600 条 usercmd 用例 + 14 个 live 场景 + boot_stress）
# -> build\regress\SUMMARY.txt，失败场景最多 3 次尝试（2 次重试，失败日志保留）
# 加 -Iips 追加 5 个 IIPS 地图 live 场景（共 28 项，结束后自动移除 junction）

powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_server.ps1
# 按 dedicated.cfg（map / iips_cache / live / cmd_file / log）常驻开服，Ctrl+C 退出
# 也可直接 codol_dedi --server（内置无头默认环境，地图默认 mp_firingrange）
```

流程：

1. CMake + MSVC 生成 32 位宿主（`/BASE:0x0EA00000 /FIXED /DYNAMICBASE:NO`）
2. `tools/make_engine_image.py` 生成 `engine_319_clean.bin`（首次或缺失时）
3. `tools/merge_host.py` 把宿主节合并进引擎尾节，输出 `build\bin\codol_dedi.exe`
4. 运行期用 `--server`（产品入口，内置无头默认环境）或 `--probe`（诊断入口，
   环境由调用方提供）驱动 `Com_Init` / `SV_Map` / 帧循环

宿主链接基址 `0x0EA00000` 与合并位置 `HOST_RVA = 0x0E600000` 满足
`0x400000 + 0xE600000 = 0xEA00000`，因此宿主编译期生成的绝对地址在运行期天然正确；
只有导入描述符/Thunk 里的 **RVA** 需要加 `HOST_RVA`（TLS 目录字段是 VA，宿主当前无 TLS 目录）。

**硬约束**：合并镜像 `tail vsize ≤ 0x98000`（当前 0x94000，/Os /Gy 后）。
`merge_host.py` 超限时**直接构建失败**；超过该值 `Com_Init`
在 `0xBECB10` 失败；新增功能优先把大缓冲/大表改 `VirtualAlloc` 堆分配。

## 5. 当前能力（0.2.0-dev）

```
codol_dedi --selfcheck   校验镜像头、7 个锚点函数，退出码 0
codol_dedi --info        只打印镜像事实
codol_dedi --server      产品入口：内置无头默认环境，常驻帧循环
                         （地图默认 mp_firingrange，OL_SV_ZONE_NAME 覆盖）
codol_dedi --probe       诊断入口：无头驱动引擎，环境由调用方提供
                         Com_Init -> SV_Map -> SV_RunFrame，可选 live 循环
```

`--probe` + 环境变量（详见 [CHANGELOG.md](CHANGELOG.md) 速查表）已可离线跑通：

- 地图：`mp_firingrange`、`mp_killhouse_sh`（原生 .ff）；IIPS `.ifs` 提取的
  地图共枚举 87 个 token，**87/87 全部可载**，且 **87/87 全量 live 验证通过**
  （`test_iips_maps.ps1 -All -Live`：每张图 `SV_Map returned` +
  `[live] online` + `[live] step>=64`；默认矩阵 10 张全 OK；DLC 图依赖 zone
  暂存缓冲补丁与提取器修复，见 CHANGELOG 2026-12-05）；批量判定见
  `tools\test_iips_maps.ps1 -All`（3 次重试）
- 缓存：`tools\cache_manifest.ps1` 生成 `build\iips_cache\MANIFEST.csv`
  （SHA-256 + 来源 .ifs），`-Verify` 校验完整性，`-Clean` 清理无来源条目
- 移动/碰撞：引擎 CM、PMove、真实 usercmd 位流、冲刺、宿主跳跃
- 战斗：装备状态机、武器伤害曲线/部位/遮挡、击杀与重生
- 对局：回合、时间限制、比分上限、终局重开、联机 2..8 客户端模拟
- 姿态：站/蹲/卧（宿主模型，速度倍率 1.0/0.65/0.2）
- 快照：84 字段帧 + 可选实体段（按客户端读取器 0x671170 的字段表/codec
  编码，独立解码往返覆盖 6 个 eType；eType14 因 hints==2 第二遍依赖客户端
  基线而暂不发送）

**网络层未实现**：UDP 28960 按用户指示冻结，当前没有真实客户端接入。

`--bootcheck` 实测输出：

```
TLS dir = RVA 0x9e8eb8 size 0x18   (want 0x9e8eb8 / 0x18)
_tls_index=0 tls_block=0x0EA992F0
static entry-chain check: OK
```

入口链逐字节校验：`0x8427DB E8→0x8527BB / E9→0x84266E`、`0x84266E 6A 58`、
`WinMain 0x37EE40`、`Com_Init_Try_Block 0xFD9B0`、`Com_Init 0xFCEE0`、`Com_Frame 0xFEA20`。

**`--boot` 目前不能当服务端用**：它只绑定 8 个 CRT 启动槽，引擎 `_cinit` 的 2318 个
静态构造器会命中其余未绑定的 IAT 槽（仍是零售值），必然崩溃。这是下一步要解的。

## 6. 下一步（按可行性排序）

1. **地图**：87/87 个 IIPS 地图 token 全部可载且 live 验证通过
   （`test_iips_maps.ps1 -All -Live`，见 HANDOFF §12.49）；
   大地图 node_* 实体由宿主过滤，Com_Error 由宿主 jmp_buf 捕获。
2. **快照细节**：idx34 ViewHeight 接入宿主姿态高度（站 60/蹲 40/卧 11）；
   实体段实机核对（需网络解冻/客户端）。
3. **空间治理**：若继续加功能，把大表（firingrange 武器表 ~8.5 KB、诊断表等）
   改堆分配，保持 `tail vsize ≤ 0x98000`。
4. **网络层**：复用 `CODOL_SERVER_319_20261021` 已验证的 UDP 28960 协议——
   **仅在用户解除冻结后**。
5. **打包**：地图/zone 外部目录 + `dedicated.cfg` + `start_server.bat` 双击即开服。

## 7. 已知限制

- **网络层（UDP 28960）未实现**：用户明确冻结；本宿主不会监听、不会应答客户端。
- 合并镜像 `tail vsize > 0x98000` 时 `Com_Init` 确定性失败（0xBECB10）。
- `mp_cargoship` 曾依赖 0x2D290000 处 dump 期模块；宿主现在在启动时预留该
  区域，回归中的 `live_iips_cargoship` 已稳定 PASS。87 个地图 token
  全部实测 `SV_Map` + live 成功（见 §5）。
- 大地图实体串中的 `node_*`（AI 寻路/掩体节点）在宿主侧被过滤（本服不跑 AI）；
  若将来接 AI，需要实现 node_* 的 spawn 函数。
- 引擎原生跳跃/姿态链在合成 playerState 上不可用（PM_CheckDuck 每帧清零
  viewHeightTarget），已由宿主物理/姿态模型接管。
- `.tvm0` 之外的引擎代码可能还有运行期才解码的部分（`.tvm0` 已按运行期内容固化）。
- 引擎自身的 TLS 目录由 merge 恢复（RVA 0x9E8EB8）；宿主按需补齐 slot 0（`ol_tls_capture`）。
- 镜像的 `ImageBase` 固定，不能用 ASLR；与任何占用 0x400000 的宿主导航器不兼容。
