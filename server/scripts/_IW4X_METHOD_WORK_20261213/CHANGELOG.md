# 更新日志 / 手册（codol_dedi）

> 本文件是**面向接手者的变更日志 + 速查手册**。详细的逐条技术记录（含证据、
> 地址、失败根因）在 [HANDOFF_FOR_NEXT_AGENT.md](HANDOFF_FOR_NEXT_AGENT.md)
> 的 §12.x；本文件只做按日期的汇总与索引。
>
> 当前版本：`0.2.0-dev`（2026-12-04）
> 产物：`build\bin\codol_dedi.exe`（引擎镜像内嵌，入口 `ol_start`）
> 状态：**服务端玩法内核已离线跑通；网络层按用户指示冻结。**

---

## 0. 一页速查

```powershell
cmd /c tools\rebuild.cmd                    # 构建 + 合并（BUILD_AND_MERGE_OK）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_regression.ps1
                                            # 23 项回归，日志 build\regress\SUMMARY.txt
                                            # 加 -Iips 追加 5 个 IIPS 地图场景（28 项）
powershell ... tools\run_probe.ps1 -Seconds 15 -Log probe_x -Live -CmdFile build\walk.bin
```

| 开关 / 环境变量 | 作用 |
|---|---|
| `-MapName <map>` / `OL_SV_ZONE_NAME` | 地图（`mp_firingrange` 默认，`mp_killhouse_sh` 已验证） |
| `-Live` / `OL_LIVE` + `-CmdFile` | 常驻 live 循环 + usercmd 位流 |
| `-TwoP` / `-Clients N` | 第二玩家 / 总客户端数（2..8，堆分配；回归测 1/2/4/8） |
| `-LiveTimeLimit <ms>` / `-LiveScoreLimit <n>` / `-LiveRestart <ms>` | 对局规则 |
| `-JumpWire` | 跳跃（按键来自位流；宿主竖直物理） |
| `-ExtraBtns <hex>` / `-ForceStance stand / crouch / prone` | 调试注入 |
| `-SnapEnts` | 快照实体段（按 eType 选表） |

**硬约束**：merge 后 `tail vsize ≤ 0x98000`（当前 0x97000，余 4 KB）。超限 →
`Com_Init` 在 `0xBECB10` 失败。新增功能优先把大缓冲/大表改 `VirtualAlloc`。
本轮还把 merge 的尾部终点从 host `SizeOfImage` 改为"实际携带节的末地址并对齐"，
`.rsrc`/`.reloc` 不再虚占尾部空间。

---

## 2026-12-07

### P0 审查修复（代码审查见 `analysis/CODE_REVIEW_AND_PLAN_20261207.md`）

- **日志栈溢出**：`log_box()` 的 `head[96]` 在 caption ≥66 字节时越界
  （前缀 31 + caption≤120 + `" text="`6）；现按剩余空间截断。
- **D3D 空实现 ABI**：`SwapChain::Present` 补第 4 个参数、`GetBackBuffer`
  补第 5 个参数并返回 `g_fakeSurf`；2D/体积纹理 `AddDirtyRect/Box` 与
  立方体 `GetLevelDesc` 按各自原型拆分（立方体 `AddDirtyRect` 有 face 参数，
  保持 3 参数）；`GetVolumeLevel` 不再 S_OK+NULL，改 `E_FAIL`。
- **playerState 缓冲**：主/2P/`ol_run_pmove` 由 0x420 改为 0x4000 堆分配
  （反汇编：PMove 读 `ps+0x3888/0x3918`，且 +0x3918 被用作位数组索引）。
  tail 0x92000 → **0x91000**。
- **`-Clients N` 差一**：未设 `-TwoP` 时补 join client 1；`live_clients4/8`
  断言改为精确快照长度（143/198，实测 4/8 个实体）。
- **`out_origins` 索引**：按客户端槽位 `i*3` 写（此前写重生序号 `n*3`）；
  gametest 新增“client0 断开、client1 重生”断言。
- **IIPS 产品入口**：`run_server -IipsCache` 现在设置 `OL_IIPS_CACHE=1`
  并检查 setup 退出码。
- **IAT**：移除 `kExtras` 对 `0xCA80FC`（应为 GetStartupInfoW）与
  `0xCA82E4`（应为 GetModuleHandleW）的错误覆盖（依据
  `analysis/offline_resolve/offline_identity.csv`）；写入边界收紧到
  `0xCA8764`（`__xc_a` 起 0xCA8768）。
- **节点过滤越界**：`ol_filter_node_entities` 改按 `ln + ln/2 + 8` 分配。

### 测试/脚本可信度

- `run_regression`：失败尝试的日志保留为 `<name>.attemptN.out`，重试通过的
  场景标注 `(pass on attempt N)`；`boot_stress` 每轮先删旧 `.out` 并要求
  正向 `[svdrive] dvars set: mapname=...` 标记；新增“源码比 exe 新”硬失败
  （`-AllowStale` 可绕过）；`Clear-OlEnv` 清空全部 `OL_*`；补生成 `walk0.bin`。
- `test_iips_maps`：每次尝试前删旧 `.out`；成功判定排除 fault/FATAL；
  Live 要求 `step>=64`；有 FAIL/NO-IFS 时 `exit 1`；junction 清理进
  `try/finally` 并校验 reparse point。
- `setup_iips_cache`：检查提取器退出码；`-Remove` 拒绝删除非 junction；
  失败路径清理本次创建的 junction。
- `run_probe`/`run_server`：不再全局 kill 所有 `codol_dedi`；`run_server`
  传播服务端退出码。
- `merge_host.py`：先写 `.tmp` 再原子替换，避免截断产物。
- 版本号 `main.c` 0.1.0 → 0.2.0-dev；`--probe` 帮助文本更正；
  `--iatcheck` 有未绑定槽时返回非 0。
- 陈旧产物（`ol_probe.c.bak_p2refactor`、根目录 `.obj`、临时脚本/日志）
  移入 `_cleanout_20261207/`。

### 产品化与加固（同日第二轮）

- **`--server` 读取 `dedicated.cfg`**：支持 map / iips_cache / live /
  cmd_file / cmd_key / time_limit / score_limit / restart / clients / log；
  行内 `#` 注释；`+set <key> <value>` 与 `+map <map>` 覆盖 cfg；
  显式环境变量优先。cmd_file 无 key 时默认 `1234ABCD`。启动打印
  `cfg : live=... cmd_file=...`。`dedicated.cfg` 增加 `cmd_key = 1234ABCD`。
- **PE/启动加固**：`ol_pe_info` 校验节表落在镜像内、`SizeOfHeaders <=
  SizeOfImage`；`tls_runtime_check` 先校验 `_tls_index` 再索引；
  `ol_boot.c` 的 VirtualProtect 失败改为 WARN；`ol_atexit` 注释明确
  “只登记、不执行”（致命退出路径调用引擎析构不安全）。
- **脚本**：`run_probe -CmdFile` 缺失直接退出 4；`run_server` 支持 cfg
  `cmd_key` 与相对 `-Cfg`；`cache_manifest -Clean` 在 IIPS 目录缺失时
  拒绝执行并汇总删除失败；`gen_entity_field_map.py`/`gen_usercmd_stream.py`
  改用工程相对路径 + `CODOL_REF_DIR`；回归临时 cases 文件用 GUID 唯一名；
  `run_server` 已传播退出码。

### P1 第三轮：per-client 快照 + eType14 origin 修正

- **per-client playerState 快照**：`codol_snap_equip_t.client_num` → idx59；
  live 快照块每 tick 为每个 connected 客户端各建一帧（c=0 保持原日志格式，
  c>0 打印 `[snap] c=N step=... len=...`）；`first` 按客户端独立；新增
  `codol_snapshot_set_no_prime()` 防止 ci>0 消耗 blob priming。
- **client1 模拟**：抽出 `ol_live_init_client1()`；`-Clients N>=2` 现在推进
  client1（此前只 join 不模拟）。实测长度：4 客户端 143/144，8 客户端
  198/199，2P 115/116；回归 `live_clients4/8` 增加 c=3/c=7 精确长度断言。
- **eType14 origin 紧凑编码**：零基线写 `(iv+0x1000)^0x1000`（原实现漏
  XOR，解出 `iv-0x1000`）；新增往返单测。raw eType14 仍不发送，线上字节不变。
- 设计工作流（10-agent）同时确认：eType14 pass2 需真实 golden/字节对齐证据；
  同进程换图需先解决 CM_LoadMap 主查找名来源；DXT 门需先闭合越界归因。
  详见 HANDOFF §12.58。

### 换图 / DXT 证据收集（opt-in）

- `OL_SV_SHUTDOWN_TEST=1`：在 headless 下调用 `SV_Shutdown`（EDI=0xC7341D8，
  栈参数 0）验证清场安全性。首次因未设 EDI 在 0x6175CA AV；修正后
  **shutdown 正常返回**（sv1/3/4 1→0），进程与 live 循环继续运行。
- `OL_ZCOPY_ALL=1`：扩展 memcpy 归因（AllocationBase + OVERRUN 检查，
  默认只打印越界与前 4 条样本）。实测 mp_afghan：干净跑正常，开启钩子后
  两次都在 col_map 解析阶段失败 —— 证明该钩子本身扰动启动，DXT 归因需改为
  更轻量的 VEH/单点计数。详见 HANDOFF §12.59。
- `OL_SV_REMAP=<map2>`：同进程换图实验成功（mp_firingrange → mp_killhouse_sh）：
  第二 SV_Map 返回后实体串指针由 16C5C910 变为 19E277D0，live 出生点从
  (355,1371) 变为 killhouse (3596,-230)，tick/快照继续。回归新增 `live_remap`
  （默认 22 项 / -Iips 27 项）。详见 HANDOFF §12.60。
- 两项均默认关闭，回归路径不变。

### eType 位游标 + DXT 容量门（opt-in）

- **eType13/15/14 origin payload 改为字节游标语义**：反汇编确认
  `0x66EE10`（raw32）与 `0x66ED70`（eType14 高 8 位）都在 `+0x1c` 字节游标
  读写，不碰位指针。编码器改用 `bw_bytes`，自测读取器改用 `sbr_byte`；
  `OL_SNAP_TEST` PASS。这关闭了“5bit+8bit 字节对齐”疑点（实为双游标）。
- **DXT 归因**：`0xC427F0` 是 memmove（重叠走 0xC429B0 反向拷贝）；入口钩子
  仍会改变启动，故 `OL_ZCOPY` 只安装两个块拷贝点（0xBE898E/0xBE89AA）。
  mp_highrise 捕获 4 次真实越界（越过 64KB 块 0x200/0x400/0x600），afghan 0 次。
- **`OL_DXT_GATE=1`**：越界时截断到下一个 VirtualQuery region 边界；highrise
  4 次 clamp、afghan 0 次，启动/live 正常、无 fault。默认关闭。
- 详见 HANDOFF §12.61。

### 换图产品化（单次/延时）

- `OL_SV_REMAP` 支持单张图切换，`OL_SV_REMAP_AFTER_MS` 延时切换；
  切换后重解析 spawn 表并让已连接玩家在新图重生（实测出生点随图变化）。
  mp_firingrange → mp_killhouse_sh / mp_nuked 均验证。
- `dedicated.cfg` / `--server` / `run_server.ps1` 支持 `remap`、`remap_after`；
  `run_probe.ps1` 新增 `-Remap` / `-RemapAfterMs`。
- 回归新增 `live_remap`、`live_remap_delayed`（默认 23 项 / -Iips 28 项）。
- **链式切换（同进程第二次）暂不支持**：换回已加载图时 CM_LoadMap DB 查找落空
  （stage 0x49d4d2 → 0x61704B AV）；换第三张图时 zone 装载 exit(-1)。
  当前口径为一进程一次换图，多轮换需重启。详见 HANDOFF §12.62。

### 链式换图根因定位

- 新增 `OL_CMLOAD_DIAG=1`：在 CM_LoadMap 入口打印两个路径参数。实测每次
  arg1（`level+0x1c`，主查找）为空串，一直走 arg0（`level+0xac`）回退。
- 更正 `ol_cm_wrap` 的注释（pushad 后 [esp+36] 是 arg0），并把诊断调用包进
  pushad/popad（cdecl helper 会破坏 ECX=CM_LoadMap 的 this）。
- 链式失败实锤：A→B→A 时第二次 shutdown 后 CM_LoadMap 的回退查找桶空
  （stage 0x49d4d2 → 0x49DAD0 空指针 AV）；A→B→C 时 zone 装载 exit(-1)；
  最新的 A→B→A 在第二次 `SV_Shutdown`（0x4EA7D0→0x61C140）内部阻塞不返回
  —— **shutdown 不可重入**。链式换图暂不实现，产品口径保持一进程一次。
  详见 HANDOFF §12.63。
- **更正（同日第三轮）**：曾加过一个"回填最近一次 level 指针"的补丁并据此
  宣称 A→B→A 打通 —— 实测三次尝试只有一次侥幸通过，另一次崩在
  `0x665A19`（ecx=0x77E1C58，另一张图的 CM 节点全局）。CM 平面/节点数组是
  单图全局，回填等于混用两张图的数据。**补丁已删除，`live_remap_chain`
  已从回归移除**；回归稳定为 26 项（25 项 + GSC），一次换图仍由
  `live_remap` / `live_remap_delayed` 覆盖。

### 实体 from 基线跟踪（修复 clientNum/ground 解码为 0）

- 取证确认客户端实体语义：同号同 eType 的第二帧命中上一帧实体数组槽作为
  from；正 codec 解码 = 写入位 ^ 基线；`newEntity` 不阻止命中。origin codec
  在 `[-83,-78]` 特例区间内被零基线保护，但 **clientNum(8)/ground(11) 不在**，
  宿主每帧写绝对量会被解成 `ci^ci=0`、`2046^2046=0`。
- 实现每客户端（8 槽）每实体号（2048）的上一帧 280B 基线表（堆分配），
  同号同 eType 写 newEntity=0 并相对 from 编码；remap 时清零（对齐客户端
  0x5BEC9A）。新增两帧往返自测；eType1 帧2 合法地变短（101→99）。
- `OL_SNAP_TEST` PASS。详见 HANDOFF §12.64。
- 未证风险：通用 origin 的 16 位居中形式用 0xC7AF6C8/CC/D0 中心常数（超出
  镜像），宿主按 center=0；若 mapCenter 非零首帧大坐标会解错，需真实客户端确认。

### eType14 pass2（实现，默认关闭）

- 从镜像抽出 eType14 的 11 个 hints==2 记录（idx1..11）并实现第二遍编码
  `bw_et14_pass2()`（无 skip 位、复用 from 基线规则），新增 pass1+pass2 自测。
- **默认仍整体省略 eType14**：pass2 是位流与字节游标（0x66EC30 / 0x66ED70 /
  0x66EE10）交错的流，自建读取器无法证明与真实客户端一致（本地实验在 -80 的
  字节游标处失步）。`OL_SNAP_ET14_PASS2=1` 可开启实验路径，失败只打印不致命。
- 顺带修复 `-72` 的编码：`bw_bits(0,1)+bw_bits(d,8)` 会因 bw_bits 仅在字节
  边界同步 bit 而错位，改为一次 `bw_bits(d,9)`。
- 详见 HANDOFF §12.65。

### 链式换图打通 + mapCenter 闭合

- **mapCenter 闭合**：运行时实测 flag(0x77D8260)=0xFFFFFFFF → 解析器直接用
  0xC87A48C 的空串，0xC7AF6C8/CC/D0 与 0x33E7910 均为 0。宿主按 center=0
  编码正确，此前的未证风险解除。
- **链式换图 A→B→A 打通（后已撤回）**：第二次 SV_Shutdown 实际正常返回（此前为超时误判）；
  真正失败点是换回已加载图时 [0x77E1C98] 被留成 0。曾加"记录最近非空 level
  指针并在 remap 时回填"的补丁，一次实测通过；**但重跑不稳定**：一次卡在第二次
  shutdown，一次崩在 0x665A19（ecx=0x77E1C58，另一张图的 CM 节点全局）。CM 平面/
  节点数组是单图全局，回填等于混用两图数据。**补丁已删除，`live_remap_chain`
  已移出回归**；一进程只支持一次换图（`live_remap` / `live_remap_delayed`）。
  详见 HANDOFF §12.66（含更正）。

### 大地图导航图为 0 节点（已修，实测）

- **根因**：大地图（实体数 > 1900）先过滤 `node_*` 并用过滤后的 lump 替换
  `es`/`ln`，而导航图建在过滤之后 —— 注释写"before it is filtered"，与代码
  相反。highrise 实测 2856 → 1025（1831 个 node_* 被丢），图必为空。
- **修复**：过滤前保存 `nav_lump`/`nav_len`，图从原始 lump 建。
- **实测**：highrise `[nav] graph: 1831 node(s)`；client0 从 (-1584 6000 3248)
  移到 (-1553 6274 3248)。`live_nav_bots` 断言改为"图非空"，并新增
  `live_remap_chain_guarded`。详见 HANDOFF §12.68。

### 链式换图：受控降级（实测，不再崩溃）

- 实测更正两条静态推断：运行期 map_ents 池是 head=0x01CDB528 / limit=128
  （不是镜像里的 2）；`[0x77E1C98]` 是 col_map 资产 +0x98 的拷贝，值为
  map_ents 池节点地址（firingrange 0x0295FED4 / killhouse 0x0295FEF8）。
- 第三次加载复用 zone 槽 18 → 资产未重注册 → +0x98 为 0 → 0x61704B AV。
  用引擎全卸载 0x49F9F0 强制走新槽：**不可用**（掉进渲染路径，
  0x13503420 触发 0xC0000096）。
- **已实现**：按图缓存 map_ents 记录并在重载时恢复（第三张图解析出 876 个
  导航节点、64 个出生点）；`[0x77E1C58]` 为空时停掉 live 模拟并打印诊断，
  **不再崩溃**。
- **未做到**：第三次加载的碰撞数据没有真正重载。详见 HANDOFF §12.70。

### GSC VM 静态映射（用户指定必做项）

- 新增 `tools/gen_gsc_vm_map.py` → `src/ol_gsc_opmap.inc`（240 项操作码表 +
  表哈希 0x4F0CAB0E / handler 链式哈希 0x81BA1701）、`src/ol_gsc.c/h`
  （运行期从**已加载镜像**重算并断言 + 静态指令解码器）、
  `analysis/GSC_VM_STATIC_MAP.md`。
- 事实：解释器 0xA41F70；循环头 0xA41FF0；分发 0xA4200E
  `jmp [ecx*4+0xA435F4]`；opcode 0x02..0xF1；指令 = 1 字 opcode + 0..N 字操作数；
  178 个有 handler / 62 空操作 / 7 数据相关宽度。关键宽度（0x40=1、0x43=3、
  0x4C=2、0x80=2、0xEF=4 …）在自测里逐项断言。
- 更正 §12.3 的误判：`_PLAINTEXT_PROJECT` 的 `.gsc.bin` 解压后是 **GSC 源文本**，
  3.19 在运行期用 0x4A0060 从源码编译，不存在随包字节码。
- 回归新增第 10 项 `OL_GSC_TEST`（`[gsctest] PASS (0 failures)`）。详见 HANDOFF §12.67。

---

## 2026-12-06

### 回归加固 + 产品入口（A1–A4）

- **boot_stress**：回归新增 12 次连续快速启动，断言 0 fault，把
  §12.52 的 Com_Init 竞态修复变成永久回归。默认回归 19→21 项，
  `-Iips` 24→26 项（新增 boot_stress + live_clients8）。
- **live_clients8**：新增 8 客户端模拟场景（`total=8` + `clients=8` +
  8 实体快照 `len=1[7-9][0-9]`，实测 184 字节；4 客户端为 129）。
- **实测**：`run_regression.ps1 -Iips` → **total=26 failed=0**。
- **`--server` 产品入口**：main.c 之前写着 “not implemented”；现在内置
  与 `run_probe.ps1` 相同的无头默认环境（显式环境变量优先），
  自动切到由 exe 路径推导的 `..\..\..\COD OL` 游戏目录，
  默认地图 `mp_firingrange`，日志默认 `<exe 目录>\codol_server.log`。
  坑：probe 用 CRT `getenv` 读环境，必须用 `_putenv_s`（不是
  `SetEnvironmentVariableA`）设置才可见。`run_server.ps1` 改用 `--server`。
- **文档一致性**：README 产物大小（当前构建 241,602,560 B）、回归项数（21/26）、
  tail 0x90000（--server 代码增加 0x1000，仍余 0x8000）；CHANGELOG 速查表同步。

### A5：实体段按客户端读取器 0x671170 修正

- 静态审计（42-agent）确认读取器语义：24 张 63 字段表、3 位跳号、
  6 位 lastChanged、`0x6701D0` 按 codec 分派、hints==2 第二遍。
- 修正编码器偏差：
  - clientNum/ground 补 **1 位 presence**（正 codec 先读 1 位再读 8/11 位）；
  - origin 按 `(eType, offset)` 选 codec：eType13 全原始 32 位、
    eType15 x/y 原始 32 位、eType14 压缩浮点；
  - lastChanged 改为实际写出字段的最大 index，eType 取 `raw[4]`；
  - 非 raw 路径的 `put_u8` 改 `bw_bits(8)`（原实现会破坏位流）；
  - **eType14 实体不发送**（hints==2 第二遍依赖客户端基线，宿主无基线）。
- 黄金向量：无实体的 FIRST/LATER 仍逐字节比对；实体帧改用读取器语义的
  独立解码验证（eType 0/1/13/15/21/23，字段序列 + presence + 总位数）。
- `OL_SNAP_TEST` PASS；tail 0x90000 → 0x92000。
- IIPS 偶发失败加固：`setup_iips_cache.ps1` 在两条路径都验证
  `main\zcache\<map>.ff` 可见（失效则重建 junction 并 exit 5），
  `run_probe.ps1 -IipsCache` 在 setup 失败时退出 3。

### A7：空间预算门、IAT 计数、日志清理

- `merge_host.py`：`tail vsize > 0x98000` 直接构建失败（不再产出无法启动的 exe）。
- `OL_ENGINE_IAT_COUNT` 手写 380 → `sizeof` 推导（实际 383）：补绑
  CoInitialize / CoTaskMemFree / CoInitializeEx 三个从未绑定的槽；
  启动日志 `[iat] bound 414, failed 0`。
- 删除 build 根目录 73 个 ≥1 MB 历史 probe 日志，回收 1.8 GB。

### A6：背景 fault / protector thunk 定性

- 0xC53388 = CRT SSE2 memset 清零 clipmap hash；Win_Hunk_Allocate
  提交向下取整；VEH 的 commit-and-retry 安全，保留。
- 0xC42847 = DXT 解码的 memcpy 越界（渲染图像池，每槽 0x800000）；
  当前由 VEH 恢复，87 图可载；彻底修复需按真实 zone 尺寸分配（未做）。
- 0xBEC967 = 渲染命令 arena 按需提交；宿主启动已提交 0x2D000000..0x2D800000，
  最近 17 份回归日志已 0 个 `[livefault]`。
- 0x5BF3E0 = 保护器 stolen-bytes 入口（call 0x569B2019）；opt-in stub
  `xor eax,eax; ret` 栈安全，被 stub 的是客户端断线/状态例程，保持跳过。
- DB 读锁单次查询无超时：评估后不改辅助线程（线程安全风险），保留文档化。

---

## 2026-12-05

### R3：大地图执行期崩溃修复（highrise/afghan/crash_tropical/cross_fire/overgrown）

- **根因一：实体上限。** G_Spawn（0x4ED190）在实体数达到 2046 时
  `Com_Error(2,"423")`。mp_highrise 实体串有 2856 块，其中
  `node_pathnode` 1410、`node_negotiation_*`/`node_cover_*` 421。客户端由
  GSC 的 spawn 函数把 node_* 转成路径点并释放 gentity；本宿主不跑 GSC，
  节点全部滞留。新增 `ol_filter_node_entities`：实体数 > 1900 时复制一份
  去掉 `classname "node_*"` 的实体串（块间补 `\n`），level+4 指向副本。
  highrise：2856 → 1025。
- **根因二：Com_Error 的 longjmp 落到已作废的栈帧。** Com_Error（0x4F82E0）
  经 CRT TLS jmp_buf（`fs:[0x2c]->slot0->+0x10->+8`）longjmp。启动期
  0x4F8B20 在该槽装了 jmp_buf；宿主从 WinMain 帧循环驱动 SV_Map 后该帧已
  作废，SV_Map 内任何 Com_Error 都会跳进回收过的栈 → 野跳转（每次目标不同）。
  现在 `ol_sv_map_main` 在 SV_Map 期间装入自建 jmp_buf（引擎 `_setjmp3`
  0xC435C0 初始化），Com_Error 回到宿主：记录 0x33E7958 的消息
  （`[comerror] SV_Map aborted by Com_Error: ...`）并放弃本次加载，
  结束后恢复原指针。
- **实测**：`tools/test_iips_maps.ps1` 默认 10 图 **OK=10 / FAIL=0**；
  highrise live 正常走位（`[live] step=64 ... state=1`）；
  回归新增 `live_iips_highrise`，`-Iips` 全量 **22/22 PASS**。

### 空间治理 + 全量地图枚举

- 宿主加 `/Os /Gy`：`.text` 0x46D8E → 0x3D42E，`SizeOfImage` 0x6F000 →
  **0x66000**，合并 tail **0x98000 → 0x8F000**（重新获得 36 KB 余量）。
- 修掉被 /Os 暴露的诊断缓冲区溢出：`[firstfault]` 的 `l[200]` → `l[512]`，
  `raise_hook` 的 `line[400]` → `line[2048]`（`[cxxcatch]` 最多 8 条）。
- `test_iips_maps.ps1` 加失败重试；`-All` 枚举 87 个 token：
  **单遍 78 OK / 9 FAIL**，其中 2 张为 Com_Init 偶发（复测 OK）→ **80/87 可载**。
- 剩余 7 张（battlecity ×2 / deathmarch_chap1_c / hunted_spring /
  nightshift_sh / suburbs / tunisia）：引擎 zone 解码 `rep movsd`
  （0xC42847 ← 0xBE898E）越界写相邻保留页；DLC/addon zone 数据问题，
  已记录待深入。mp_bridge / mp_con_spring 为战役图，无 MP 出生点（正常）。
- 新增 `tools\run_server.ps1`（选图 → 按需缓存 → 无头常驻）。
- 打包：`dedicated.cfg`（`map`/`iips_cache`/`live`/`cmd_file`/`log`）+
  `run_server.ps1` 读取配置（`-Cfg` 可换路径，命令行覆盖）；实测
  `[live] online … clients=1`、`[live] step=256 … state=1`。
  坑：PowerShell 变量名大小写不敏感，`param([string]$Cfg)` 与 `$cfg`
  是同一变量，哈希表已改名 `$conf`。
- GSC 缺口结论：维持宿主玩法模型，**不执行 GSC**；`node_*` 过滤保留。
  若将来做 AI/机器人或依赖地图脚本，单独立项做脚本 VM bring-up。
- 背景噪声（P2）：缺失 iwi/模型（8 条搜索路径 × 每个资源）已确认无害
  （引擎回退默认贴图）；CreateFile 追踪器默认只记 `.ff`，`OL_CFTRACE=1`
  恢复全量，highrise 日志 ~900 KB → ~170 KB，回归 22/22 不变。
- **7 张 DLC 图全部修复**（详见 HANDOFF §12.48）：
  - zone 图像暂存缓冲在 0xBEA90E 硬编码 0x180000（分配器 0xBF5530 按 2×
    分配 = 3 MB），大 DLC 纹理解码越界写。新增 `install_zonebuf_patch`
    改为 0x1000000（32 MB），**默认启用**（`OL_ZBUFSZ` 改大小、
    `OL_NO_ZBUF=1` 关闭）。
  - IIPS 提取器：无闭合 `IWff0100` 的 .ifs 现在提取到 EOF；
    .ifs 选择优先 token 完全等于地图名（避免选中更大的 addon 文件，
    修复 mp_deathmarch_chap1_c）。
  - 实测 tunisia / battlecity / battlecity_mountains / nightshift_sh /
    suburbs / hunted_spring / deathmarch_chap1_c 全部 `SV_Map returned`。
  - `-All` 全量矩阵 **OK=84**，3 个 FAIL 均为 Com_Init 偶发 0xC4A7A1
    （fallen_sh / fav_tropical / killhouse_sh），逐图重测 OK →
    **87/87 个地图 token 全部可载**；矩阵重试改为 3 次/1.2 s。
- 回归扩展到 **24 项**：新增 `live_iips_cargoship`、`live_iips_boomtown`
  （IIPS live 场景共 5 个），实测 24/24 PASS。Com_Init 偶发故障
  （0xC4A7A1，Com_Printf 被垃圾返回地址调用后 strlen 读野指针）改为
  最多重试 3 次、间隔 1.2 s。

### 87 张图全量 live 矩阵 + 缓存清单

- `tools\test_iips_maps.ps1 -All -Live -Seconds 12` 单遍跑完 87 个地图 token：
  **OK=87 total=87**（`build\regress\iips_live_run.txt`）。每张图都
  `SV_Map returned` + `[live] online`，并推进到 `[live] step>=64`
  （多数 256–320）；无 FAIL、无补测。
- live 判定收紧：必须同时出现 `[live] online` 与 `[live] step=N`
  （进入循环但一步没走不再算通过）。
- 新增 `tools\cache_manifest.ps1`：缓存清单 / SHA-256 完整性校验 / 陈旧条目清理。
  实测 87 个 .ff（2,823.8 MB），stale=0，`-Verify` 0 difference。
- 打包：新增根目录 `start_server.bat`（双击入口，转发参数给 `run_server.ps1`）。

### R9 玩法内容扩容：只做校验，不塞数据

- 结论：客户端只认 custom1/custom2 两个背包，loadout 定义在 `.gsc.bin`
  字节码里（宿主不执行 GSC），没有证据就不能新增武器/背包。
- 已做：`ol_weapondef_selftest` 对全表 23 条做内容校验（名字、非负字段、
  伤害曲线随距离不上升）；18 条 firingrange 档位实测全部单调。重建后
  `OL_WEAPON_TEST` PASS，全量回归 24/24 PASS，tail 0x8F000 不变。
- 解除阻塞需要真实客户端的其它背包 usercmd 上报 / configstring loadout 表 /
  可执行 GSC 源（详见 HANDOFF §12.51）。

### Com_Init 偶发启动失败（0xC4A7A1）已定位并修复

- 根因：Com_Init 的 sound-alias 初始化（0x40E200）查询
  `soundaliases/channels.def` 时，提供该 rawfile 的
  **localized_code_pre_gfx_mp** zone 的注册可能尚未由 IFS worker 完成
  → DB 查不到 → `Com_Error("88 %s")` → longjmp 到已作废帧 →
  strlen 崩溃。并发/连续启动时约 10–20% 复现。
- 修复：`install_soundalias_wait` 在 0x40E200 入口按墙钟等待（最多 5 s）
  DB 条目出现再执行原函数；`OL_NO_SAWAIT=1` 关闭。参数顺序必须是
  (type, name)。zone 真的缺失时等待超时后仍按原路径报错（资产缺失仍致命）。
- 实测：4 并发 × 12 轮 **0/48**（7 次靠等待救回，约 15 ms）、
  4 并发 × 10 轮 **0/40**、连续 40 次 **0/40**（修复前 22/40）、
  回归 **24/24 PASS**。
- 同时修正 `ol_iat.c` 的 CS 惰性初始化：只有 DebugInfo==-1 且字段非零的
  section 才视为已初始化（dump 期伪初始化如 0x081A5648 会被安全重建）；
  首次初始化加自旋锁并用 `__finally` 释放（详见 HANDOFF §12.52）。


---

### 玩法内核（阶段 P0–P6 + 审计）

- 引擎 `SV_Map` 主线程化：`mp_firingrange` zone 由引擎 IFS worker 真正加载，
  CM 碰撞（2159 brushes）可用；`SV_Map returned` 稳定复现。
- 引擎 PMove 闭环：真实 usercmd 位流解码（600 用例 0 mismatch）→ 视角/转向/
  冲刺/撞墙滑行；`pm_type=5` + 混淆 AngleVectors 指针的运行时密钥。
- 宿主模块：装备状态机、武器六档伤害曲线、命中部位、AABB+CM 遮挡、护甲/
  击杀记账、重生、回合/时间限制/比分/终局、友军不计分。
- 双人 PvP：移动/开火/命中/死亡/重生/回合重同步全链。
- **对抗式审计**（31 agents）：9 个根因修复——client1 重生被撤销、死亡玩家
  仍行动、重生不补弹、友军计分、ADS 恒 0、reliable 背包未消费、墙遮挡
  方向差一条命令、跳跃静态状态、实体段 eType 表错误（详见 HANDOFF §12.28）。

### 跳跃 / 姿态

- 引擎跳跃链静态定论：`PM_CheckJump 0x40C810` 八门、`PM_CheckDuck
  0x417D10..0x418925`、速度常数 39；实测引擎原生链在合成 ps 上不可用。
- 宿主竖直物理（gravity 800 / jump 270 / CM 落地）；按键 0x400 来自真实位流。
- 姿态：静态确认高度 60/40/11、速度倍率 1.0/0.65/0.2；宿主 stance
  （0x200 蹲 / 0x100 卧，250ms 防抖），速度缩放与 viewHeight 回写。

### 快照

- 84 字段帧 + 实体段（按 eType 表选 index，编号=client+1）。
- **逐字节黄金对照**：参考 `snapshot.c` 原样编译，产出 84/84/101 字节向量，
  `OL_SNAP_TEST` 关闭全部覆盖后 memcmp 全等。
- 实体段独立读位器往返校验（eType1：字段 {0,1,2,6,30,47}、lastChanged=47、
  origin 还原、终止号 2047）。

### 地图 / 装备 / 工程化

- 地图名参数化；**`mp_killhouse_sh` 跑通**（col_map 解析、SV_Map、出生点
  `(3596 -230 48)`、live 移动）。`mp_cargoship` 卡在 dump 期 0x2D290000
  模块依赖（已记录）。
- custom2 槽位修正：1158 = **m9gold_mp**、317 = **defaultknife_mp**。
- `tools\run_regression.ps1`：8 组自测 + 600 用例 + 10 个 live 场景，
  失败自动重试一次；连续 19/19 PASS。
- 空间治理：`host_hdrs`、实体缓冲、`g_seen_*`、额外客户端 ps/pm 改堆分配；
  `tail vsize` 从 0x97000 压回 0x95000。

### 外部项目 r1xo 审计与 IIPS 地图提取

- 外部 `r1xo-server`（`f:\下载`）：AGPL-3.0 的 r1-server fork，**只有二进制、
  无源码**，不能链接/移植；仅可作为未来网络层的黑箱 oracle。其 IIPS 机制
  （`codol_319IipsPath`/`CachePath`、IFS2.dll、`_ifs_index.tsv`）在零售引擎
  里不存在，需宿主自实现。
- **但它的发现直接可用**：IIPS `.ifs` 容器里内嵌的就是 `.ff`。新增
  `tools/extract_ifs_ff.py`（只读 IIPS，输出 `build\iips_cache\`），解出的
  firingrange/killhouse `.ff` 与 `COD OL\main` 中的文件**逐字节相同**。
- 用解出的 .ff 临时放入 `main` 实测：**mp_nuked / mp_dome / mp_offshore /
  mp_mountain / mp_mogadishu_sh 均能 `SV_Map` 成功**（dome 已验证 live 移动）；
  afghan/crash_tropical/cross_fire/overgrown/highrise 因 dump 期模块依赖
  在执行期崩溃（与 cargoship 同类）。
- 结论：不引入任何外部代码即可把可用地图从 2 张扩到 ≥7 张。
- **已实现无污染加载**：`ol_boot.c` 的 zone 前缀 shim 支持 `OL_IIPS_CACHE=1`
  （`run_probe -IipsCache`），`tools/setup_iips_cache.ps1` 建
  `COD OL\main\zcache -> build\iips_cache` junction 并解出地图；实测
  nuked/dome/offshore/mountain/mogadishu 均 `SV_Map` 成功，**不再向
  `COD OL\main` 复制任何 .ff**（测试后 junction 已移除；默认 19 项回归仍全绿）。

### 出生点 / 地图矩阵 / 快照 ViewHeight

- 出生点解析改为逐实体块，并接受 `mp_*spawn*`（`mp_dm_spawn`、`mp_tdm_spawn` 等）；
  firingrange/killhouse 的出生点从 2/1 个变为 64 个（上限），
  offshore/mountain/mogadishu 不再是 0。新增 `-SpawnCensus` 普查开关。
- `tools/test_iips_maps.ps1`：批量提取→缓存加载→SV_Map 分类，输出
  `build\regress\iips_matrix.txt`；默认 10 图 OK=5、FAIL=5。
- 快照 `view_height` 字段接入宿主姿态（60/40/11，idx34/idx38）；黄金向量不变。

### IIPS 缓存产品化（R5/R6）

- `run_probe.ps1 -IipsCache` 现在要求 `-MapName`，并自动调用
  `setup_iips_cache.ps1 -Map`（按需提取 .ff + 建 junction），不再需要手动准备。
- `run_regression.ps1 -Iips` 追加 `live_iips_nuked` / `live_iips_dome`
  两个场景；断言改为“地图身份 + live 推进”
  （`map identity overridden: '<map>' … [live] step=64`），不再钉具体出生坐标
  （R1 改动出生点顺序后坐标会漂移）。`live_killhouse` 同步采用该断言。
- 实测 **21/21 PASS**，结束后 junction 自动移除，无残留进程。

---

## 2026-12-03（前序）

- 无头推进：`Com_Init` 返回、跳过前端、WinMain 帧循环、`Com_Frame` 首跑；
  渲染线程/IFS worker 等待协议（0xBECB10）成为后续卡点。
- 宿主自建玩法栈的骨架（ol_usercmd / ol_game / ol_equip / ol_weapondefs /
  ol_combat / ol_fire / ol_server / ol_snapshot）。
- 详细记录：HANDOFF §7–§12.25。

---

## 已知问题 / 未完成

| # | 项 | 说明 |
|---|---|---|
| 1 | 网络层 UDP 28960 | **按用户指示冻结**，未实现；真实客户端未接入 |
| 2 | `mp_cargoship` | 依赖 0x2D290000 处 dump 期模块；killhouse 可替代 |
| 3 | 快照实体段/ViewHeight 实机核对 | ViewHeight 已接姿态；实体段未过真实客户端（网络冻结） |
| 4 | 引擎原生跳跃/姿态 | 合成 ps 上不可用（CheckDuck 清零），已由宿主接管 |
| 5 | 实体段实机 | 未经真实客户端验证（网络冻结） |
| 6 | 镜像尺寸 | 上限 0x98000，余 0x3000；扩容前先做堆化 |
| 7 | 回归偶发 | 连续启动多个 probe 时偶发一次 Com_Init 失败，脚本自动重试 |

## 证据索引

- 构建/回归：`build\regress\SUMMARY.txt`、`build\regress\*.out`
- 关键单次运行：`build\probe_2p_*`、`probe_jumpwire_0.out`、
  `probe_map_kill_live.out`、`probe_cli4_combat.out`、`probe_st3_*`
- 逐条技术记录：`HANDOFF_FOR_NEXT_AGENT.md` §12.25–§12.36
- 参考实现：`CODOL_SERVER_319_20261021\`（只读）
