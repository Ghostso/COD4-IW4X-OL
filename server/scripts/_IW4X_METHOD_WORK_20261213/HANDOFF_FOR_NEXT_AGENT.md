# 交接文档：给下一位接手 agent / 工程师

> 本文件为**接手者**而写：假设你没有任何本轮对话的上下文，只拿到这个工程目录。
> 目标、现状、命令、地址约定、坑、下一步都在这里。先读完 §0–§4 再动手。

---

## 0. 一句话现状（2026-12-08 更新）

> **12-08 增补（以本段为准，下方 12-04 段保留作历史）**
> - 回归：全量 **29/29 通过**（`tools\run_regression.ps1`，含 GSC 表校验、
>   导航自测、换图 remap / delayed / ABA / ABC / rot4、8 客户端）。
> - **同进程换图已可链式**：SV_Shutdown 后释放旧图 zone（`0x49F4D0(idx,0)`
>   + 槽名清理）再加载新图；4 图轮换实测每次 CM（`0x77E1C50/58/94`）都重建
>   （§12.71）。**§12.66 "一个进程只支持一次换图"与 §12.69/§12.70 "链式不可用"
>   均已被 §12.71 取代。**
> - 大地图导航图已修（highrise 1831 节点，§12.68）。
> - 未闭合事项清单见 **§13**。
> - 网络层（UDP 28960）仍未实现；真实客户端未接入。

宿主在 `--probe` 模式下已经把 3.19 引擎无头推进到**可玩服务端内核**：
地图加载（默认 `mp_firingrange`，另有 `mp_killhouse_sh` 已跑通）、引擎 CM
碰撞、PMove、真实 usercmd 位流、武器/伤害/击杀、重生/回合/比分/终局、
宿主跳跃与姿态、2..8 客户端模拟、快照编码（含按 eType 选表的实体段）
均已离线跑通，并有一条 23 项（`-Iips` 28 项）的自动化回归。**网络层（UDP 28960）按用户指示
冻结，未实现；真实客户端未接入。**

## 0.1 快速手册

```powershell
# 构建（唯一正确入口）
cmd /c tools\rebuild.cmd                      # 期望输出 BUILD_AND_MERGE_OK

# 全量回归（8 组自测 + 600 条 usercmd 用例 + 14 个 live 场景 + boot_stress）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_regression.ps1
# -> build\regress\SUMMARY.txt ；失败场景最多 3 次尝试（2 次重试），失败日志保留

# 单个 live 运行（1P/2P/跳跃/姿态/回合/比分/第二张地图 ...）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\run_probe.ps1 `
  -Seconds 15 -Log probe_x -Live -CmdFile build\walk.bin
powershell ... -Live -TwoP -CmdFile build\fire.bin -CmdFile2 build\idle.bin
powershell ... -Live -MapName mp_killhouse_sh -CmdFile build\walk.bin
powershell ... -Live -JumpWire -CmdFile build\jump.bin
powershell ... -Live -TwoP -LiveScoreLimit 1 -LiveRestart 1500 ...
```

常用环境变量（`run_probe.ps1` 都有同名开关）：

| 变量 | 作用 |
|---|---|
| `OL_LIVE` / `OL_PM_CMDFILE` / `OL_PM_CMDFILE2` | 启动常驻循环与命令流 |
| `OL_LIVE_2P` / `OL_LIVE_CLIENTS` | 第二玩家 / 额外客户端总数（2..8） |
| `OL_LIVE_TIMELIMIT` / `OL_LIVE_SCORELIMIT` / `OL_LIVE_RESTART` | 对局规则（ms / 分数 / 终局重开 ms） |
| `OL_JUMP2` / `OL_JUMPHOST` / `OL_JUMP` / `OL_JUMP_PMTYPE0` | 跳跃实验（推荐 `-JumpWire`，按键来自位流） |
| `OL_EXTRA_BTNS` / `OL_FORCE_STANCE` | 额外按钮注入 / 强制站蹲卧（调试） |
| `OL_SNAP_ENTS` / `OL_SNAP_PMTYPE` | 快照实体段 / pm_type 覆盖 |
| `OL_SV_ZONE_NAME` | 地图名（`-MapName`） |
| `OL_SV_*` | 引擎启动/zone/CLI 驱动门（见 §6、§12） |

**硬约束**：合并镜像 `tail vsize ≤ 0x98000`（当前 **0x94000**）；超过即
`Com_Init` 失败。新增功能优先把大缓冲/大表改 `VirtualAlloc` 堆分配。

---

## 0.2 历史现状（2026-12-03，保留）

`build/bin/codol_dedi.exe` 已经能把 3.19 引擎**无头**推进到 `Com_Init` 返回，
**不出现任何可见窗口**，稳定存活 >50s 无 fault。默认路径会进入前端/菜单事件循环
（`0x4F9240`，不会跑游戏帧）；用 `OL_SKIP_UI=1` 跳过前端入口后可进入 WinMain 的帧循环
（`0x77FA04`）并**首次执行 `Com_Frame`**，但第一帧后卡在 `0xBECB10` 的渲染等待协议。
它**还不是服务器**：引擎是纯客户端构建（没有 `dedicated` dvar），当前没有 UDP 28960 监听。
下一步核心：解 `0xBECB10` 握手，再在宿主侧提供服务端逻辑 / 驱动 `SV_*` 与 Netchan。

---

## 1. 工程目标与产物

目标（来自根目录 `README.md`）：做一个像 `iw4x-server` 那样**自带引擎的独立 EXE**，
双击只起服务端，不经过 TCLS / WeGame / IIPS / TP3 / ACE，也不进入游戏。

产物结构（关键事实）：

- `codol_dedi.exe` 是 PE32，**ImageBase 固定 0x00400000**（无 `.reloc`，不能 ASLR）。
- 前 7 个节就是 3.19 引擎镜像本身；宿主代码在最后一节 `.tp3` 尾部（RVA 0xE600000）。
- 引擎源镜像：`engine_319_clean.bin`（241,537,024 B，由 `tools/make_engine_image.py` 生成）。
- 合并工具：`tools/merge_host.py`；入口链/锚点说明见 `README.md` §2、§4。

目录：

```
src\           宿主 C 代码（见 §5）
tools\         构建、合并、反汇编、扫描脚本
analysis\      历史分析与本轮报告（headless_bringup_20261203\ 是本轮）
build\         构建输出 + 原始运行日志（probe_*.txt）
engine_319_clean.bin   引擎镜像源
README.md      架构与镜像来源说明（必读）
```

---

## 2. 构建与运行

### 2.1 构建（本机唯一可用链路）

```powershell
Set-Location "D:\BaiduNetdiskDownload\使命召唤OL\CODOL_DEDICATED_319_20261130"
cmd /c tools\rebuild.cmd
# 期望最后一行: BUILD_AND_MERGE_OK
# 产物: build\bin\codol_dedi.exe  (241,537,024 B)
```

`tools\rebuild.cmd` = `cmake --build build --config Release` + `python tools\merge_host.py`。
CMake 需要 `E:\BuildTools\...\cmake.exe`（脚本里写死了路径）；MSVC 14.44，32 位。

### 2.2 运行探针（本研究的主要手段）

**工作目录必须是完整游戏体**，否则 zone/配置文件找不到：

```powershell
$wd  = "D:\BaiduNetdiskDownload\使命召唤OL\COD OL"
$out = "...\build\probe_out.txt"
$env:OL_FIXA='1'; $env:OL_NOMODAL='1'
Start-Process -FilePath "...\build\bin\codol_dedi.exe" `
  -ArgumentList "--probe" -WorkingDirectory $wd `
  -RedirectStandardOutput $out -RedirectStandardError "...\build\probe_err.txt" -PassThru
# 观察 45–60s 后 Stop-Process
```

注意：

- **不要**把 stdout 留空：probe 想写 `probe.log` 到游戏目录，沙箱会 `err=5` 拒绝，随后回退 stdout。
  用 `-RedirectStandardOutput` 抓取。
- `+set dedicated 1` 这类引擎参数是**无效**的（§6），不要浪费时间。
- 探针默认已把窗口隐藏（§7.4），不会再把全屏黑窗弹给用户。

### 2.3 环境变量开关（`src/*.c` 里的 `getenv`）

| 变量 | 作用 |
|---|---|
| `OL_FIXA=1` | 应用启动相关的字节补丁（本轮运行都用） |
| `OL_NOMODAL=1` | 消息框一律返回 IDOK，不阻塞 |
| `OL_MIN` | 关闭大部分探针/钩子（最小化） |
| `OL_KEEPRENDER` | **放行真渲染线程**（对照实验用；会触发空文件名致命退出，别当主路径） |
| `OL_NOSTAGE` | 关闭 stage 标记 |
| `OL_NO_TRACE` | 关闭 IAT trace wrapper |
| `OL_DBNULL_OFF` | 关闭 DB miss→NULL 补丁 |
| `OL_TECHSTRICT` | 关闭技术集缺失容忍（恢复 Com_Error） |
| `OL_PROBE_LOG` | 指定 probe 日志路径 |
| `OL_SKIP_UI=1` | **跳过前端入口**（NOP `0x4FDAC6` 的 `call 0x4FD900`），使 WinMain 帧循环可达、`Com_Frame` 首次执行（§4） |
| `OL_NOWATCH_1968` | 关闭 `0x01968000` 页写监视（默认开启，用于抓 `[0x19689C4]` 写入者） |
| `OL_WATCH_TEST` | 页监视自检：向 `0x019689C4` 写 0，应看到一条 `[watch19689C4]` |
| `OL_WAKE_EVENTS` | 实验：idle 线程对 worker 事件 `0x7886E64/0x7886E60` SetEvent（**已否证**：引擎随后在 `0xBDFF5B` 崩） |
| `OL_IFS_REWAKE` | 实验：`[0x239B11C]`（IFS 批次）非 0 时补发 `SetEvent(0x7886B9C)`（**无效**：worker 正忙在渲染器完成链，不在等待点） |
| `OL_EVTRACE=1` | 启用重追踪钩子：WaitForSingleObject / CreateEventA / SleepEx / ReadFileEx（会调用额外 API，可能扰动时序，默认关闭） |
| `OL_OVLPOLL=1` | idle 线程轮询最后一个 ReadFileEx OVERLAPPED 的状态（`[ovlstat]`）与 BA8 事件状态（`[ba8st]`） |
| `OL_MARK_RFEX=1` | 在 ReadFileEx 完成例程 0x484740 入口装 stage 标记（**会影响 APC 路径**，仅诊断用） |
| `OL_STUB_5BF3E0=1` | 实验：把运行时补丁 thunk `0x5BF3E0`（原 `call 0x569B2019`，保护模块地址）改成 `xor eax,eax; ret` |
| `OL_ASSET_DIR` / `OL_EXP` / `OL_ZONEFIRST` / `OL_INLINE_RUNWORKER` / `OL_SKIP_RINIT` / `OL_NOSKIPRENDER` | `ol_boot.c` / `ol_probe.c` 里的历史实验开关，改前先读用法 |

---

## 3. 地址与反汇编约定（最容易踩的坑）

- **运行期 VA = 0x400000 + RVA**。
- 本镜像所有引擎节的 `PointerToRawData == VirtualAddress`，因此
  **文件偏移 = RVA = 运行期 VA − 0x400000**。
- 工具用法（两个都基于 capstone）：

| 工具 | 参数 | 输出地址含义 |
|---|---|---|
| `python -I tools\disasm_pe_rva.py <exe> <startRVA> <endRVA>` | RVA | 直接打印**运行期 VA**（0x400000+RVA） |
| `python -I tools\disasm_off.py <exe> <fileOffset> <len>` | 文件偏移 | 打印的是**文件偏移**；+0x400000 才是运行期 VA |
| `python -I tools\_scan_ref.py <exe> <hexVA>` | 绝对 VA | 扫 4 字节小端立即数引用（找全局变量读写点） |

例：要反汇编运行期 `0x4FD7A4` → `disasm_pe_rva.py ... 0x0FD7A4 0x0FD880`；
要反汇编运行期 `0xBEC9B0`（该节 file offset == `VA−0x400000`）→
`disasm_off.py ... 0x7EC9B0 0x1A0`，输出里 0x7EC9B0 对应运行期 0xBEC9B0。

> 历史教训：这两个工具都混用过，导致把 `0xC1F5B0` 当成 `0x81F5B0`、对着零区反汇编。
> 反汇编前先确认“我要的是 VA 还是文件偏移”。

---

## 4. 当前实测状态（证据可复查）

运行 `--probe`（`OL_FIXA=1 OL_NOMODAL=1`）约 50s：

| 项 | 结果 | 证据 |
|---|---|---|
| `Com_Init` 返回 | ✅ stage `0x004FDA08` 命中 | `build/probe_hd2.txt` 第 56312 行附近 |
| 进入主循环 | ✅ `0x004FD98B`，尾跳 `0x4F9240` | 同上 |
| `Com_Init` 之后 fault / 错误弹窗 / 退出 | **0 / 0 / 0** | 三份日志统计均为 0 |
| 可见窗口 | ❌ 无：`CODO visible=False`，仅控制台可见 | 运行时 EnumWindows，见 `EVIDENCE_EXCERPTS.txt` §5 |
| 显示模式被修改 | ❌ 不会（`ChangeDisplaySettingsA` 被拦截） | 钩子安装日志 |
| UDP 28960 | ❌ 无监听（`netstat`/`Get-NetUDPEndpoint` 空） | `EVIDENCE_EXCERPTS.txt` §6 |
| `dedicated` dvar | ❌ 不存在（仅遥测字符串 `server_hardware_*_dedicated`） | `EVIDENCE_EXCERPTS.txt` §7 |
| `Com_Frame` 执行 | 默认路径 **0 次**；`OL_SKIP_UI=1` 时 **第 1 帧执行**后卡住 | `build/probe_skipui3.txt` |
| `[0x19689C4]` 写入者 | ✅ 已定位：`0xC08379`（`mov [edi-4],eax`，来自 `0xC08330` 的 CreateQuery 初始化） | `build/probe_watch2.txt` 的 `[watch19689C4]` 行 |

### 4.1 帧循环结构（2026-12-03 新增）

- `Com_Frame (0x4FEA20)` 全镜像只有 1 个调用点：`0x77FA64`，在 WinMain 帧循环
  `0x77FA04 { …; call Com_Frame; call 0x759890; jmp 0x77FA04 }`。
- 默认路径下 `Com_Init_Try_Block` 末尾 `0x4FDAC6` 调用 `0x4FD900`（加载前端 `menu`/`ui_mp`），
  后者尾跳 `0x4F9240` 事件循环，永不返回 → WinMain 帧循环不可达 → 帧计数 0。
- `Com_Frame` 自身尾部 `0x4FEB19` 也有 `jmp 0x4FD900` 的第二前端入口。
- `OL_SKIP_UI=1`：NOP 掉 `0x4FDAC6` 的调用后，控制流回到 WinMain，帧循环命中 `0x77FA04`，
  `Com_Frame` 执行 1 次；随后停住。真实调用链（`[stackscan]` 实测）：
  `Com_Frame (ret 0x4FEB0A) → 0x4F7DA0 → 0x4A0010 (ret 0x4F7E58) → 0x67CA80`。
- `0x67CA80` 是 worker 泵：轮询 `WaitForSingleObject([0x7886E64],0)` 与
  `WaitForSingleObject([0x7886E60],0)`，两者都 signaled 才返回；被 idle 的渲染 worker
  不会 signal 它们 → 主线程原地循环。
- **事件语义**（挂钩 ResetEvent/SetEvent 后确定）：
  - `[0x7886E64]` = IFS 批次完成事件。投递路径 `0x49DE91` 复位它并写
    `[0x239B11C]=n`、`SetEvent(0x7886B9C)`；IFS worker（body `0x49F2E0`）在
    `0x49F280` 排空批次后 `0x49F2C8 SetEvent(E64)`。
  - `[0x7886E60]` = 另一条 worker 队列事件，由 `0x4995EB` 置位。
- **当前卡点细化（2）**：`OL_EVTRACE=1` 追踪显示 I/O 不是瓶颈——第 5 次
  `ReadFileEx`（`main/code_post_gfx_mp.ff`, offset 0x40000）在 OS 层已完成
  （`GetOverlappedResult` 返回 `got=0x40000`，`OL_OVLPOLL=1` 可复现），
  同时 IFS worker 的栈已在渲染器回调链里：
  `0xBD148C ← 0xBD240A ← 0xBD5161 ← 0xBD28BA ← 0xBCD5A8 ← 0xBCF4D3 ← 0xBC88EB
   ← 0x483AE4 ← 0x483BB3 ← 0x483ED8`（zone 解析 → 渲染器）。
  `[wait]` 显示 BA8 始终 signaled；真正的阻塞在渲染器解析/上传路径，不在事件或 I/O。
- **新发现（`OL_NO_TRACE=1` 跑更快时暴露）**：帧路径 `0xBDFF50` 读
  `[0x11C3BC4]`（渲染资源数组 `0x11C3BB8`、stride 0x10、count `[0x11C3BB0]` 的
  首项 +0xC 字段），运行时该字段被写成 `0x90040`/`0x2A053E` 这类非对象值 →
  `mov ecx,[eax]` AV。已加启动清零 + VEH 兜底（跳 null 分支 `0xBDFF6A`），
  该点不再 AV，但引擎随后在 `0x569B2019` 野地址崩溃 —— 说明对象后续仍被使用，
  不能简单跳过。下一步要查资源数组的填充循环与对应 D3D 创建调用。
- **运行时补丁 thunk**：`0x5BF3E0` 在 dump 里是 `call 0x569B2019`（保护模块地址，
  镜像外）；源 EXE 同一 RVA 是字符串（`flash.ui…`）——dump 时被保护器改写。
  独立宿主不加载该模块 → 调用必跳野地址。实验开关 `OL_STUB_5BF3E0=1`。
- **探针修复（重要）**：
  - VEH 里保存的 `EXCEPTION_POINTERS*` 在 `__except` 中解引用是 use-after-free；
    现已深拷贝 RECORD+CONTEXT。
  - 保护器会移除我们的 VEH → idle 线程每 500ms 重新注册。
  - `0x406D1388`(SetThreadName) 与 `0x4001xxxx`(调试输出) 通知异常必须在 VEH 吞掉，
    否则会穿到 main 的 `__except` 结束引擎。
- 修复后帧路径继续推进，下一层问题：`[lowcall] target=0` / `[badcall] … skipped`
  ——引擎调用假层返回 NULL 的函数指针；“跳过调用”的栈/返回约定模拟不正确，
  随后在 `0x4B05B8`（落在 `lea` 指令中间）AV。下一步要么提供非 NULL 实现，
  要么按调用约定正确模拟跳过。
- **安全替身对象（已实现）**：`g_olFakeResObj` / `g_olFakeResVtbl`
  （槽 +8 ret4、+0x18 ret8、+0x1C ret16）。VEH 在 `0xBDFF59/0xBDFF5B`、
  目标 0 且返回地址 `0xBDFF63`、以及 `0xC1F51B` 三处替换对象并重跑原指令，
  用真实 call/ret 保持调用约定。实测有时能到 `Com_Frame n=1`。
- **仍存在的非确定性**：部分运行在 Com_Init_Try_Block 的 `WIN_INIT_ERROR` 分支
  （`[p77] a0=0xDBD8BC`）里于 `0xC4A7A1`（CRT 字符串扫描）崩溃，`frame=0`。
  下一步先让初始化稳定（查 `0x4FD9F5` 的检查为什么时过时不过）。
- **渲染同步门（已定位/已打补丁）**：`0x4F7950` 先 `call 0x5BF3E0`（保护器 thunk），
  非渲染线程随后 `Sleep(1)` 轮询 `[0xC9FFD48]` 等渲染线程排空；idle 渲染线程导致
  IFS worker 空转。`OL_SKIP_UI=1` 下追加两个补丁：`0x4F7964 je→jmp`、
  `0x4F7955 call→NOP`。空转消失，但暴露下一层：`0x19C164`（栈地址）执行 AV
  （`[depstack] ... ra=0x0081E03D`），即资产/IFS 代码 call 了指向栈的野指针。
- **战略分叉**：dump 镜像持续出现保护器改写页 / dump 进程指针（0x5BF3E0、
  0x11C3BC4、0x1CFDC25E backing 等），逐点补丁在转移问题而非收敛。当前证据
  更支持“宿主驱动 SV_* 服务端路线”或先取得干净镜像；继续客户端路径需先明确
  要修复的结构集合。

### 4.10 2026-12-03 晚：帧循环首次推进到 n=2（本轮进展）

> 证据：`build/probe_aud9.txt` / `probe_aud10.txt`（`OL_FIXA=1 OL_NOMODAL=1
> OL_NO_TRACE=1 OL_SKIP_UI=1`，工作目录 `COD OL`）。

四个独立根因已修，逐条都有日志佐证：

1. **mss32（Miles 音频）槽位 ABI 桩**（`src/ol_iat.c`）
   - `[slot 0x00CA872C] call#6 site=0x00820B03` 之后 `[depstack]
     at=0x0019C164 ... ra=0x0081E03D` 的真正原因：该槽位从未绑定，
     probe 的通用桩 `xor eax,eax; ret` **不弹 stdcall 参数**，导致
     `0x820A90` 的 `pop edi/esi/ebx/ebp; ret` 整体错位 4 字节。
   - 修复：`is_client_only("mss32.dll")` 的槽位改为按导入名 `@N` 后缀生成
     `mov eax,0; ret N` 机器码桩（`ol_noop_stub` / `name_args_bytes`）。
   - 三个离线解析器没能命名的空洞按调用点形状补上：
     `0xCA86DC @4`、`0xCA872C @4`、`0xCA8730 @28`（7 个参数，0x820473）。
   - `[iat] bound 411, failed 0`（此前 408，且空洞运行时跳进 dump 残页）。
2. **0xBDFF50 野 vtable 的恢复栈修正**（`veh_first_chance`）
   - 原代码在目标 0 且返回地址为 `0xBDFF63` 时只 `Esp += 4`，但
     `0xBDFF59` 会重新执行 `push 1; push eax`，导致恢复后栈矮 8 字节。
   - 改为 `Esp += 12`（弹掉返回地址 + 两个参数）；同时去掉
     `at < 0x10000` 门限（vtable 槽也可能是 0x725F6D6F 这类文本数据）。
3. **两处保护器改写页**（`OL_SKIP_UI` 分支）
   - `0x5B1490` 函数入口被改写为 `call 0x569B2FB9`，后 5 字节里残留原
     prologue 的 `0x14`：还原为 `55 8B EC 83 EC 14`（栈 cookie/局部量与
     后续 `[ebp-0x14..]` 完全吻合）。
   - `0x5B15EC` 函数体内被插入 `call 0x569B2C99`，后续字节
     (`01 BC 86 3C3C0000`…) 是完整引擎指令：NOP 该调用；其所在输入块由
     `0x5B15CA` 的 `jle` 强制走跳过分支（无鼠标的专服不需要）。
4. **DB 空闲链表被合成条目截断**（`ol_bootstrap_white`）
   - 引擎在 `0x49C72A` 按 `entry+0 = next` 建空闲链表；probe 在
     `0xBE7A36` 把 104 个槽位改写成“活跃条目”（`entry+0 = 资源类型`），
     正好把链表在该处折断。分配器走到该槽时把类型值（5）当作指针 →
     `[0x1CDB524]=5` → `0x49C790` 的 `mov edx,[esi]` AV（IFS worker 反复
     触发 26 次）。
   - 修复：注入后从表头遍历，把 reserved 区间整体摘链
     （`[dbpool] reserved slots=0x68 head=0x02508E70`）。

实测结果：

- `[frame] Com_Frame n=1` 后**继续推进**：`[frame_rate] frames=2 delta=2
  dt_ms=5860`，主线程栈在 `Com_Frame → 0x4FE6B9` 正常路径上。
- `[dbpool]` 之后的 `0x49C7F3` AV 计数 **0**（此前 26）。
- 新卡点（客户端内容上限）：COM_Frame 的渲染器每帧钩子
  `0x4FE6DB mov ecx,[0x779570C]` 在无渲染器时为 NULL——已用
  `0x4FE6D9 jne→jmp` 跳过（`[probe] 0x4FE6D9 renderer hook -> skipped`）。
  继续推进后引擎以**自身资源上限**退出：

  ```
  [msgbox:W] site=0x0077FB5B text=超出12000 'material' 资源限制
  [engine] exit(-1) called_from=00C3DF6A
  ```

  这是客户端资源池上限（`material` 池 12000），不是崩溃。下一步要么
  定位池上限检查并提高（需要找到池表/检查点），要么按 §8 战略分叉
  转宿主驱动 `SV_*`，不再跑前端渲染资源路径。

**注意**：上述 2/3/4 的补丁都在 `OL_SKIP_UI` 分支内，默认（不设该 env）
路径行为不变。

### 4.11 2026-12-03 深夜：12000 'material' 根因与材质池守卫

> 证据：`build/probe_pool3.txt`、`build/probe_pool7.txt`（均带 `OL_POOLDBG=1`）。
> 5 路并行工作流 + 对抗复核的结论已逐字节复核。

**根因链（已确认，不是数值比较）**

1. 提示的唯一发出点是 **0x49AB10**（`WIN_EXCEEDED_LIMIT`，文字 VA 0x81A622C
   GBK「超出%d '%s' 资源限制」）。它读资源类型表：
   名称 `[0xE5C808+type*4]`，上限 `[0xE5C110+type*4]`；type=5 时分别是
   `0xDB5E7C="material"` 与 `0x2EE0=12000`。**12000 只是打印参数**。
2. 全镜像中 0x49AB10 的唯一调用点是 **0x49C67A**，条件是
   0x49C676 `test edi,edi; jne` 未跳——即资产分配回调返回 0。
3. type=5 的分配回调是 **0x49C600**：从池头
   `[base]`（base=0x26DF7F8，12000 个 0x68 节点）弹一个节点，空则返回 0。
   备用的 0x1CDF440 池（1536 个节点，0x49C6BB 建链）也会先尝试。
4. 引擎启动时 `0x4FD04F → 0x49C690` 会按三张表
   （`[0xE5C3F0]` base / `[0xE5C110]` count / `[0xE5C1C8]` init）重建所有池。
   实测 `[pool] t=251 mat_head=0x026F4860` 说明重建确实发生。
5. **真正的破坏**：type-5 的归还回调 **0x49B250** 把
   `entry+8`（资产对象指针）压回池头。正常情况下它永远是池内节点；但本
   dump 环境里缺失资产回退会在引擎 hunk 里创建材质对象
   （实测 `0x0EA44338`），它被当作池节点压入后，池头离开池范围，
   `[node]` 被当成 next，链最终返回 0 → 触发 12000 提示。
6. 池守卫前采样：`[pool] t=501 mat_head=0x0EA44338`；
   守卫后：`[matfree] drop node=0x0EA45338 base=0x026DF7F8
   type=0x00000005`，池头此后稳定在 0x026F7308。

**代码改动**

- `src/ol_iat.c`：mss32 槽位 `ret N` 桩（§4.10 已述）。
- `src/ol_probe.c`：新增 `ol_material_free_guard()`，用 5 字节 `E9` 覆盖
  VA 0x49B250（`OL_SKIP_UI` 下安装）。它保留原语义：
  - 次级池 `0x1CDF440..+1536*0x68` → 压入 0x1CDF438；
  - 材质池 `base..base+12000*0x68` → 压入 base；
  - 其余节点丢弃并记录 `[matfree]`（最多 20 条）。
- `OL_POOLDBG=1`：idle 线程每 250ms 采样一次
  `mat_head / mat_cnt / pool2 / hashcnt / rdone / rend`（最多 60 条），
  用于观察池健康度。

**实测结果**

- 12000 错误消失；池头始终在池内；`frames=3`（多次复现）。
- 新卡点：帧 3 之后主线程停在 **0xBEC9B0 渲染屏障**的
  `0xBECA64 Sleep(1)` / `0xC04A80 Sys_RunWorkerInline(1, 0xBEAAC0)` 握手处
  （`sleepcaller ra=0x00BECA69`）。该握手依赖被 idle 的渲染线程
  （0xBE23F0）完成 `0x5F1C80/0x5F1C60` 帧配对与 `[0x7886BC4]` 标志。
  实验：idle 线程强行把 `[0x7886BC4]` 置 1 **反而**退化成 frames=0，
  已撤销；该标志由引擎在渲染器单例创建后自行写入（实测
  `rdone=0x011D2980 rend=0x0134B780`），不是当前卡点的原因。
- 下一步：解 0xBEC9B0 屏障对渲染线程的真实期望（`[0x10BA350/354/358]`
  三变量 + 0x5F1C80/0x5F1C60 的配对语义），或按 §8 战略分叉转宿主驱动
  `SV_*`。

### 4.12 2026-12-03 凌晨：帧循环连续推进；客户端停在“大厅断连”

> 证据：`build/probe_rd5.txt`、`build/probe_rd6.txt`。

第二路工作流（5 分析 + 4 复核）纠正了 §4.11 末尾对卡点的判断：

- `0xBEC9B0` 不是卡点（`[0x10BA358]=0` 时直接 dec/ret）。
- 真正卡点是 `0xBEAAE0` 的 `Sys_RunWorkerInline(1, 0xBEAAC0)`（0xC04A80）：
  谓词 `0x67C9E0` 的语义是 **`[0x7886BC4]==0` 时返回 1**，即等待该标志归零；
  归零只发生在渲染线程 `0xBE2356 → 0x67C950`（`InterlockedExchange`）。
- 另有 `0xBE59FA` 的谓词 `0xBE58E0` 等 `[0x7886D48] <= 1`，以及渲染命令环
  `[0x10BA304]=head / [0x10BA364]=producer tail / [0x10BA30C]=final tail`
  的“最终尾提交”（正常由渲染线程帧函数 `0xBE4A90` 末尾完成）。

宿主侧修复（均只在 `OL_SKIP_UI` 下生效的 idle/VEH 逻辑）：

1. `idle_thread_body` 补上渲染消费端：
   - 若 `[0x7886BC4]!=0`：`InterlockedExchange(...,0)`、`SetEvent([0x7886BBC])`、
     `SetEvent([0x7886EEC])`、`[0x11C0EEC]=1`；
   - 把 `[0x7886D48]`（在飞渲染任务计数）排空到 0；
   - 命令环为空但 final tail 在前时，按 `0xBE4A90` 语义提交
     `[0x10BA364]=[0x10BA304]=[0x10BA30C]`（`[cmdring] commit` 日志）。
2. VEH 容错：渲染器清理 `0x7F3770` 对两个对象调 `[obj]->vtbl[0]` 时，
   假对象的 vtable 可能为 0（`0x7F3785/0x7F379D`，读 0）；跳过该虚调用
   （对象本来就要丢弃）。

实测：

- `[cmdring] commit head=0x34B..0x34F`：渲染帧连续推进 5 次，无崩溃。
- 随后引擎以**业务错误**退出：

  ```
  [msgbox:W] site=0x0077FB5B text=与大厅服务失去连接
  [engine] exit(-1)
  ```

  这是客户端前端的正常行为——它尝试连大厅（booking）失败。说明：
  客户端帧循环已被打通，但这条路线本身是“客户端”，不会变成专用服。

**战略含义**：客户端路径的下一步只会进入前端/大厅逻辑（需要真实大厅），
与“独立专用服”目标不一致。要继续服务端方向，应转宿主驱动 `SV_*`
（§8 路线 3）：直接在宿主里初始化游戏世界/网络层并推进服务端帧，
不跑前端/渲染器/大厅。

### 4.13 2026-12-04：宿主驱动 SV 链首次跑通到 SV_InitGameProgs

> 证据：`build/probe_sv7.txt`、`build/probe_sv8.txt`；工作流
> `analysis/headless_bringup_20261203/SV_ROUTE_WORKFLOW_RESULT.md`。

静态结论（工作流 + 复核）：

- 镜像内无 `SV_*` 符号串，但调用图完整：
  `Com_Frame → 0x4758D0 → 0x4757D0 → 0x617700 → 0x6172E0 → 0x616F60
   → 0x4EA390(G_InitGame) → 0x4EC500(spawn 实体循环)`。
- `0x617700` 惰性调用 `0x616A20`（this 在 EAX = &sv 0xC7341D8），随后要求
  `[0x77E7D1C]!=0` 且 dvar '2608' `([0xC734258]+0xC)!=0`，否则走
  `SV_Shutdown 0x6175C0`。
- 引擎网络层只有客户端角色（无 SV_Netchan）；服务端网络应复用独立战斗服
  （v0.1 C# / 319 C）的 28960 实现，引擎只当游戏逻辑库。

宿主新增 `OL_SVDRIVE=1`（`src/ol_probe.c`）：

1. 在 Com_Init 返回 mark（VA 0x4FDA08）执行 `ol_svdrive_setup()`：
   - 直接调用 `0x616A20`（EAX=&sv），跳过其中的三个客户端 UI 初始化：
     `0x75BAB0`（uiViewerAnimList，0x616BC9）、`0x616300`
     （uiViewerItemAttachTags，0x616BCE）、`0x6180B0`
     （uiViewerBundleFX，0x616BD3）——它们在 dump 镜像里会在动画排序
     `0xBEE8E5` 或空 DB 指针处崩溃，专服不需要；
   - 置 `[0x77E7D1C]=1`，把 dvar '2608' 的值置 1；
   - NOP `0x4FE6B4` 的 `call 0x4758D0`，让 Com_Frame 不再跑脆弱的客户端帧体。
2. idle 线程在 `g_svdrive_ready` 后直接调用 `SV_Map 0x617700` 一次，
   之后每 ~16ms 调用 `SV_RunFrame 0x617750`。

实测（probe_sv8）：

```
[svdrive] gate 77E7D1C=1 sv bytes: 1 0 0 0
[svdrive] host: call SV_Map 0x617700
[stage] reached VA 0x00617700
[stage] reached VA 0x006172E0
[stage] reached VA 0x00616F60
[livefault] at=0x004565AF lmark=0x00616F60
```

即已进入 `SV_Map → SV_SpawnServer → SV_InitGameProgs`。新阻塞点在
`0x616F60` 的前置调用 `0x456510`：

- `0x4565AF: mov byte [ebx+0x191642],0x17`，
  `ebx = [ [0x82C3B58]*4 + 0x1C1D188 ] ^ 0xFBB2C97A`（`0x45652C`），
  `[0x82C3B58]/[0x82C3B5C]` 是地图/模式索引，指向的表在无地图状态时是
  dump 残留 → ebx 为野指针（fault access 0x68920E1B）。
- 结论：SV spawn 需要先把地图/模式状态与 map zone 准备好（工作流预言的
  gap #3）。下一步应定位 `0x82C3B58/5C`、`0x1C1D188` 表的写者/语义，
  找到 `SV_Map` 读取地图名的来源（dvar/global），并让引擎加载 map zone。

### 4.14 2026-12-04：SV spawn 首次成功，SV_RunFrame 开始被驱动（重大推进）

> 证据：`build/probe_sv17.txt` ~ `probe_sv25.txt`；工作流结论见
> `analysis/headless_bringup_20261203/MAP_ZONE_WORKFLOW_RESULT.md`。

4.13 的新阻塞点已解（每一项都有实测依据）：

1. **`0x4565AF` 野指针 = CL 重注册表未在新进程初始化**，不是地图索引：
   `0x1C1D188` 是 8 槽 XOR 混淆 hunk 注册表，唯一填充者 `0x44B310`
   位于 `CL_Init 0x5C83D0` 内（`0x5C89B6`），而 `CL_Init` 会被静态残留
   `[0x3381398]=1` 直接短路返回。`OL_SKIP_UI` 又把 Com_Init_Try_Block
   在 `0x4FDAC6` 的 `call 0x4FD900`（该函数在 `0x4FD98B` 调
   `0x4FE740` = CL_Shutdown+CL_Init 的唯一入口）NOP 掉了。
   **修法**：`ol_svdrive_setup()` 里按引擎自己的顺序调用
   `0x5C8A70`（清 8 槽 + `[0x76638F4]`）再 `0x5C83D0(1)`（重建，
   实测槽位随机、`76638F4`/`338139C` 变为新指针）。
2. **`0x456510` 是客户端 UI viewer/材质初始化链，但它的前半段必须跑**：
   它用 dvar `mapname` 生成 `maps/mp/%s.d3dbsp` 并写入 level 对象 +0xAC
   （`0x45674C`），SV_Map 的 CM 加载依赖它。只把其中客户端调用 NOP：
   `0x45680F→0x662D90`、`0x456814→0x669A40`、`0x45684F→0xBF9150`、
   `0x456881→0x4BAAF0`、`0x4568A4→0xBEE630`、`0x4568AF→0xBED730`
   （均在无渲染上下文时崩溃）。`0x456895→0x81DF20` 被
   `[0x827F72F]` 门控，NOP 与否不影响。
3. **`0x456510` 之前的三个客户端/渲染初始化也要跳过**（`0x617001→0xBEF650`
   材质枚举+qsort、`0x617007→0xC0FEC0`、`0x617010→0x506C10`）；
   它们需要渲染上下文 `[0x10C02B0]`，该全局只由 `0xBE6826/0xBF909A/0xBF944F`
   的 R_Init 链写入，无头路径永远为 0。
4. **地图 zone 必须显式加载**：`Com_Init` 只加载 code_pre/post_gfx + ui_mp 集；
   `SV_*` 自身不加载地图。`0x49E160` 的入口布局为
   `{ char* zoneName; 1; 0; }`（见 `0x4FCC3C`），宿主在 SV_Map 前调用
   `0x49E160(&{ "mp_firingrange",1,0 }, 1, 0)`，实测打开
   `main\mp_firingrange.ff`。
5. **实体串来自 `[0x77E1C98]+4`**：`0x617045` 把该字段装入
   `[0x3143770/374]` 后进入 spawn 循环 `0x4EC500`。dump 里该字段是
   源进程 zone 堆指针（`0x1DE05270`，镜像外、读出失败），spawn 首 token
   不是 `{` → Sys_Error 342/418。
   **修法**：在 `0x617045` 的 mark 里把 `[0x77E1C98]+4` 改为宿主侧的
   最小实体串（worldspawn + info_player_start + 2 个
   info_player_deathmatch，坐标取自 `re/data/spawns.json`）。实测
   spawn 循环通过，`SV_Map returned`。

当前实测链（probe_sv25）：

```
[svdrive] host: call SV_Map 0x617700
[stage] 0x617700 → 0x6172E0 → 0x616F60 → 0x4EA390 → 0x617045 → 0x4EC500
[svdrive] entity lump injected at level+4 (234 bytes)
[svdrive] host: SV_Map returned
[stage] reached VA 0x00617750          (SV_RunFrame)
[frame_rate] frames=4
```

**后续阻塞点已解（probe_sv30）**：

- `0x6198B9` 的 edi 来自 `0x619810`：`edi = (<0x82C3B60 槽解码> type4 世界) + (clientEntityWord-1)*0x270`，client 表在 `0xC77ACC4`（stride 0x28，
  由 `sv+0x47900` 索引）。dump 里的 client_t（0x077E99A8）entity word 是残留，
  宿主把该表清 16 项后 `0x619810` 走 `eax==0` 跳过路径。
- `Com_Frame` 还会经 `0x4FEB05 → 0x4F7DA0` 跑 CL_Frame，几秒后检测到
  “与大厅服务失去连接” → Sys_Error → exit(-1)。专服 NOP 掉该调用。
- 地图 zone 加载改为 `OL_SV_ZONE=1` 门控：31MB 的 mp_firingrange.ff 会让
  IFS worker 在旧堆地址 `0x26750000` 触发 `[backing] FAIL` 并取指崩，
  当前不加载（实体串靠注入）。

**实测（probe_sv30，40s）**：无崩溃、无 exit；`SV_RunFrame` 调用 **1104 次**；
`SV_Map returned`。仍有一个非致命 `WIN_LOAD_ASSET_ERROR.1`（IFS worker
加载地图素材，NOMODAL 下只记日志）。

**已知不稳定**：约 1/3 次启动会在 Com_Init 早期失败（`0xC4A7A1` 处格式化
错误串时用坏 %s → 进程 exit 0），重跑可恢复；根因未定位。

**下一步**：确认 `G_RunFrame` 真的推进（sv 时间/实体状态）；然后把 28960
UDP 服务端（复用 CODOL_SERVER_319_20261021 / v0.1）桥接到 sv：usercmd →
写玩家状态 → SV_RunFrame → 取快照下发。引擎本身没有 SV_Netchan。

### 4.15 2026-12-04：SV_RunFrame 门控真相与引擎服务端能力审计

> 静态审计工作流 `wf_42030607-739`（4 调查 + 4 对抗校验，结论见
> `subagents/workflows/wf_42030607-739/journal.jsonl`）；
> 运行时证据 `build/probe_sv35..41.txt`。

**最重要的更正**：此前 1100+ 次 `SV_RunFrame` 全是空转。
`SV_RunFrame 0x617750` 有两个门：

- `[0x77E7D1C]`（已由宿主置 1）；
- `byte[sv+3]`（0xC7341DB）与 `byte[sv+0x2C]`（0xC734204），
  任一为 0 就跳 `0x617909` 直接返回。
  实测 spawn 后：`sv3=0 sv4=1 sv2C=0 sv8=1 dvar2117=1` —— 两道门都关着。
  `SV_Init 0x616A20` 把 `sv+0x2C` 写 0；首次 spawn 走的是
  `sv+1==0` 的早退路径（0x617307→0x61730E），不会执行设置
  `sv+3/sv+4` 的完整路径（0x61759C）。

**门打开后（`OL_SV_TICK=1 OL_SV_STATE=1/3`）实测**：

- `sv+8`（0xC7341E0）是 SV_Frame 状态，每帧从 `[ [sv+0x84]+0xC ]`
  （dvar '2117'）刷新；`0x618A00` 内联按状态 1..10 分支。
- 约 15 帧后：`universal\com_memory.cpp` 的 zone 内存 arena 耗尽
  （Com_Init 在 0x4FCFCB 只 reserve 0x180000，且 `[0x804A658]` 实测
  仅 0x41800），固定地址 commit 失败 → `内存不足` Sys_Error。
  宿主重 reserve 64MB（`OL_SV_TICK` 下）后，改成
  `WIN_RECURSIVE_ERRORS_PRETTY`：状态分支会加载 `ui_mp`、
  `vision/default.vision`、fx 素材并跑 map GSC（`mp_firingrange_fx.gsc`
  缺失）→ 脚本错误风暴 → 递归错误退出。
- 期间还修掉两个客户端侧崩溃：`0x619470`（'loc trace' 消息构造，
  0x61788F 调用）和 `0x5722B0`（0x6178F7，客户端消息/语音泵）已 NOP。
  它们只在门打开后才可达。

**引擎服务端能力（已验证的负结论）**：

- 没有独立的 `G_RunFrame`；`0x4EA7D0` 是实体池销毁（G_Shutdown），
  唯一调用者在 SV_Shutdown 链 0x6175C0，**绝不能**当帧函数。
- 没有服务端 netchan / UDP 发送 / 快照序列化发送；`0x5C2260/0x473A50/
  0x471E90/0x671170/0x671D80` 都是客户端入站解析。
- 客户端 demo 录制器里有完整快照写骨架：`0x5AD350` 快照构造、
  `0x6782A0`/`0x678110` 实体 delta 写、`0x66E7F0` 写位，
  `msg_t={+0 flag,+8 data,+0x10 max,+0x14 bytepos,+0x20 bitpos}`，
  EntityState 0x118 字节。
- 本机战斗服必须自己做 28960 收/发（复用独立战斗服实现），
  引擎侧只作为游戏状态/命令执行器。

**server_t/sv 关键字段（已逐字节确认）**：

- `sv+0x00` 初始化；`sv+3` 运行门；`sv+4` spawn 完成；`sv+0x2C` 帧门；
  `sv+8` 状态；`sv+0x30` 插值时间戳；`sv+0x34..0x48/0x64..0x78` 视角插值；
  `sv+0x80` dvar '2608'；`sv+0x84` dvar '2117'（状态源）；
  `sv+0x88` dvar '2122'（vec3 origin）；`sv+0x46AE0` origin 副本；
  `sv+0x4790C` 帧毫秒（绝对 0xC77BAE4）。
- 客户端槽数组 `0xC77ACC4`，90 项 × 0x28；`+0x00` client_t*，
  `+0x18` cmd 索引，`+0x25` active；客户计数器 `sv+0x478FC`。
- client_t 0xD8 字节，池 `0x77E9720`，`+0x06` 实体号。
- gentity 基址 = `[0x1C1D188 + [0x82C3B60]*4] ^ 0x2168F672`，
  stride 0x270；世界对象 = `[0x1C1D188 + [0x82C3B58]*4] ^ 0xFBB2C97A`；
  实体数 `[0x82E13A4]`（G_InitGame 后 =0x12）。
- 实体命令回调是 XOR 混淆指针：
  `fn = (gentity+0x1C) ^ [gentity+0x18] ^ [0xE60B34]`（另有 0xE60B38 变体），
  调用点 0x6198C6 / 0x61F9CA / 0x61FBC9 等。

**结论**：要让引擎真正跑游戏帧，还缺（a）地图 zone 内的 GSC/资产
（当前 zone 加载在 IFS worker 崩）和（b）至少一个有效客户端槽。
28960 桥接应按工作流建议：外部收 usercmd → 填槽/实体命令 →
驱动帧 → 自行序列化下发（可复用 demo 写骨架）。

### 4.16 2026-12-04：zone 变体与假客户端实验（未闭合）

- `OL_SV_ZONE_NAME` 可换地图身份（同时改 dvar 与 zone）。
  用 `coop_train_mp_firingrange` 实测：`main\coop_train_mp_firingrange.ff`
  确实被打开（`1 err=0`），GSC 也尝试 `maps/mp/coop_train_..._fx.gsc`，
  但随后仍出现 fault/longjmp；错误路径会跑到 `0x4FE740`（CL reset），
  其 zone 链表 `[0x1CD18F0]` 含坏节点，`0x4888CC` 读取时崩，最终
  WinMain 返回（exit 0）。
- `OL_SV_FAKECLI=1`（配合 `OL_SV_TICK=1`）实验：已 NOP
  `0x61FC0C`/`0x61FA54` 两处渲染 sink `0xBED7C0`（调用者按 0x10 字节
  清理栈，NOP 平衡）；把 client 池 `0x77E9720` 的 +6 实体号置 1、
  slot[0] `0xC77ACC4` 置 active（+0x25=1，+0x18=0 → 走 0x61FAD0），
  `sv+0x47900=89` 让 0x619810 跳过空槽；entity1 的
  `+0x1C = ret8stub ^ [0xE60B38]`、`+0x18=0`。
  实测：多次运行都在 SV_Map 执行中加载客户端 HUD 贴图
  （waypoint/compass .iwi）时异常终止，尚未到达第一次带客户端的
  RunFrame，因此“实体 origin 推进”仍未证明。
- 默认（不设 OL_SV_TICK/FAKECLI/ZONE）仍稳定：15–40s、1200+ 次空转
  RunFrame，无崩溃。

**建议下一步**：先修 Com_Init 的 longjmp 偶发失败（约 1/3，重跑可恢复）
与 zone 错误路径；否则任何实验都被它打断。之后再回到假客户端/网络桥。

### 4.17 2026-12-04：Com_Init 偶发失败已修（configure_mp.csv）

- 偶发失败的根因定位：`0x4F9460` 在 Com_Init 里加载 `configure_mp.csv`
  （`0x49D3B0` 再 `0x49D3D0`）；第二个查询随机返回失败 → `0x4F9494`
  调 `0x4F82E0(0,"1146 %s","configure_mp.csv")` → Com_Error → longjmp
  → `Com_Init_Try_Block` 报 WIN_INIT_ERROR → exit 0。
  证据：失败日志的 `[pf] ra=0x004F9499 fmt=0xDBD27C :1146 %s`。
- 宿主在引擎启动前 NOP 掉 `0x4F9494` 的 Com_Error 调用（3 个已压栈参数
  由既有 `add esp,0xc` 清理）。修复后连续 6/6 次 10s 运行全部存活并
  到达 SV_Map/SV_RunFrame（此前约 1/3–1/2 失败）。
  注意残余风险：若第一次查询也失败（ebx=0），`0x4F949C` 会解引用 0；
  真出此路径应把失败分支改成“提前 return 0”。
- 把 com_mem arena 扩容从 setup 移到 SV_Map 返回之后（避免影响
  spawn/zone 加载）。`OL_SV_TICK=1` 现在 3/3 稳定跑到 ~15–16 帧后
  进入已知的 GSC/资产错误风暴（`WIN_RECURSIVE_ERRORS_PRETTY`）。
- `OL_SV_FAKECLI=1` 仍不稳：假客户端安装后、第一次 RunFrame 之前，
  进程在客户端 HUD 贴图（waypoint/compass）加载阶段直接死亡
  （无 [fault] 记录），尚未进入带客户端的帧。

**假客户端隔离实验（同日补充）**：

- 假 client_t 改用宿主 BSS 对象（不再清零引擎 client 池 idx0），
  避免破坏本地客户端池。
- 用 `OL_FAKE_NOOP` / `OL_FAKE_NO_SLOT` / `OL_FAKE_NO_ENT` 隔离：
  - 只写 slot（NO_ENT）：2/2 跑到 15–23 帧后进入已知 GSC 错误；
  - 只改 entity think（NO_SLOT）：2/2 跑到 5–21 帧（其中一次崩）；
  - 两者同时写：3/3 在第一次 RunFrame 之前直接死（runframe=0）。
- 结论：**slot 激活 + 实体 think 指针改写同时存在**会在帧开始前触发
  主线程客户端代码崩溃；单独任一项都能进入帧循环。也就是下一步要定位
  的耦合点（很可能是 Com_Frame 客户端侧看到“已连接客户端”后调用了
  被我们替换的实体回调）。stub 试过 `ret 8` 与 `ret` 两种约定，
  组合场景都立即死，问题不在 stub 的栈清理。

### 4.18 2026-12-04：宿主→引擎实体状态驱动首次验证成功

- **Com_Init 偶发失败最终修法**：把 `0x4F9460`（configure_mp.csv 加载器）
  入口直接改成 `xor eax,eax; ret`（7 字节）。唯一调用者 `0x4FB143`
  对 0 返回值有 `test al,al; je return` 的正常分支，所以 Com_Init 继续。
  之前“只 NOP Com_Error”会在第一次查询也失败（ebx=0）时于 `0x4F949C`
  崩，现已被此修法取代。实测 **6/6 次 10s 运行全部存活**。
- **宿主驱动实体状态已打通**：`OL_SV_TICK=1 OL_SV_FAKECLI=1
  OL_FAKE_NO_ENT=1 OL_FAKE_PULSE=1 OL_FAKE_DRIVE=1`：
  - 假 client_t 用宿主 BSS，slot[0] active（pulse：只在 tick 窗口内）；
  - 每个 tick 写 slot+4/+8（x/y 输入），SV_RunFrame 内 `0x61FAD0`
    把它们写进 gentity+0x30/+0x34/+0x38；
  - 采样实测严格跟随：`n=8 e1=(0,64,128)`、`n=12 e1=(0,96,192)`、
    `n=16 e1=(0,128,256)`；`sv+0x4790C` 帧毫秒同步推进（每 4 帧 +125ms）。
  这是 28960 桥最关键的输入原语：外部输入 → 客户槽 → SV_RunFrame →
  gentity 状态，已被运行时证明。
- 仍未解：约 15–16 帧后每帧加载 `mp/playeranimtypes.txt` 失败
  （`0x42CE41` 置 esi=0 → `0x42CE65` Com_Error "\x1596 %s"），
  递归错误守卫 → `WIN_RECURSIVE_ERRORS_PRETTY` → exit(-1)。
  该 t036 资产在 `common_mp.ff` 里；加载 common_mp 会像地图 zone 一样
  在 IFS worker 里崩（0xEA113A7 数据区取指）。在游戏目录放 loose
  `mp/playeranimtypes.txt` 无效（DB 只从 zone 读），测试文件已删除。
- 下一步：给 `0x42CDC0`（animtypes 加载函数）提供宿主实现/合成 DB
  rawfile，或修好 zone worker 的旧指针重定位，消除每帧 Com_Error。

### 4.19 2026-12-04：专服模式成立——跳过 WinMain 客户端帧后稳定运行

**关键发现**：之前所有“每帧缺资产 Com_Error / HUD 加载崩溃”都来自
WinMain 帧循环里的 **客户端 Com_Frame**。专用服务器的正确形态是
**完全不跑客户端帧**，只由 idle 线程驱动 SV：

- 新开关 `OL_NO_CFRAME=1`：NOP 掉 WinMain 里
  `0x77FA64 call 0x4FEA20 (Com_Frame)`（5 字节）。WinMain 继续空转，
  引擎 worker/定时器不受影响。
- 新宿主实现 `ol_anim_fill`：把 `mp/playeranimtypes.txt` 的 410 字节
  明文（从 `common_mp.ff` 的 t036 资产解压得到）在
  `0x42CDC0` 的 DB 读取处直接写入引擎的 hunk 缓冲区；
  同时把 `0x42CE3D` 的状态检查改成无条件走加载分支。
  （即使不跑客户端帧，这段也在帧路径里，保留更稳。）

**实测（90 秒）**：

```
env: OL_FIXA OL_NOMODAL OL_NO_TRACE OL_SKIP_UI OL_SVDRIVE
     OL_SV_TICK OL_SV_FAKECLI OL_FAKE_PULSE OL_FAKE_NO_ENT
     OL_FAKE_DRIVE OL_NO_CFRAME
结果: survived 90s, SV_RunFrame = 2743 次,
      无 WIN_RECURSIVE、无 exit、无 [fault]
      [svtick] n=76 e1=(0,608,1216)  (输入每帧 +8/+16，严格跟随)
```

也就是说：**引擎侧已经是一个稳定、可被宿主逐帧驱动的服务端循环**，
且“外部输入 → 客户槽 → gentity 原点”链路连续 2700+ 帧无中断。

剩余工作（网络/快照）：
- 把 `OL_FAKE_DRIVE` 的写入换成 28960 收到的 usercmd 解码结果；
- 用 demo 写骨架（0x5AD350/0x6782A0/0x678110/0x66E7F0）从 gentity
  序列化快照并从宿主 socket 发回；
- 真实玩家实体需要走客户端连接建立路径（0x61BFA0）或直接按
  client_t 布局填充，且 think 回调仍需处理（FAKECLI 目前用 NO_ENT
  回避，只验证了 no-cmd 路径 0x61FAD0）。

### 4.20 2026-12-04：5 分钟持续运行验证通过

同一组 env（§4.19）连续跑 **300 秒**：

```
survived 300s
SV_RunFrame = 8896 次（约 29.6 次/秒）
无 WIN_RECURSIVE / exit / fault
[svrun] frames=8704 ms=4265340655 sv8=1 cnt=0 e1=(0,69632,139264)
```

`sv+0x4790C` 帧毫秒单调推进；实体 1 原点严格等于输入
（x = 帧号×8，y = 帧号×16），连续 8700+ 帧无漂移。
新增 `[svrun]` 每 256 帧输出一次状态（frames/ms/sv8/e1）。

至此引擎侧“专服循环 + 宿主输入驱动”已稳定可复现。下一步是网络层：
- 设计并实现 28960 UDP 收/发（可复用
  `CODOL_SERVER_319_20261021/src` 的 transport/session/netchan/
  usercmd/snapshot，或 v0.1 C# 实现）；
- usercmd 解码结果替代 `OL_FAKE_DRIVE` 写 slot；
- 快照序列化可用 demo 写骨架（0x5AD350/0x6782A0/0x678110/0x66E7F0）
  或直接按 EntityState(0x118) 布局手写。

- `0xBECB10`（`[0x10BA350/354/358]` 渲染握手）在路径上被调用但未进入其 Sleep 循环，
  不是最终阻塞点。

本轮报告：`analysis\headless_bringup_20261203\HEADLESS_BRINGUP_REPORT.md`
证据摘录：同目录 `EVIDENCE_EXCERPTS.txt`

---

## 5. 宿主代码地图（`src\`）

| 文件 | 职责 |
|---|---|
| `ol_start.c` | 镜像入口（0xE601850）→ CRT → `main` |
| `main.c` | 命令行模式：`--selfcheck/--info/--bootcheck/--iatcheck/--probe/--boot/--server`；引擎风格裸参数会被忽略 |
| `ol_boot.c` | 引擎启动准备：清零快照遗留指针（`kZeroRanges`）、asset path、zone 前缀扁平化、TLS 等 |
| `ol_iat.c` + `ol_iat_table.h` | IAT 绑定。`kEngineIat` 表把引擎 IAT 槽映射到 `dll!func`；未绑定槽写 `xor eax,eax; ret` 桩 |
| `ol_probe.c` | **本轮主战场**（157 KB）。探针主流程、所有 hook、VEH、stage/copy mark、DB 合成、窗口/线程/D3D 钩子 |
| `ol_null_d3d9.c` + `ol_null_d3d9_vt.h` | 假 IDirect3D9Ex / Device9Ex / Surface / Texture / VB / IB / SwapChain / Upload 对象 |
| `ol_image.c/h` | PE 头/节读取辅助 |

`ol_probe.c` 里按主题搜索这些函数名即可定位：

```
install_wnd_hooks       窗口/显示模式钩子（create + win32u 4 槽）
install_sleep_probe     Sleep 调用者探针（定位等待点用）
install_iat / ol_iat_bind_*     IAT 绑定
veh_first_chance        所有 AV/异常容错（D3D 空对象、backing 页、渲染上下文野指针、栈执行策略）
ol_bootstrap_white      默认材质/技术集 DB 条目合成
install_db_miss_null_patch / install_technique_null_tolerance
install_thread_sampler / install_frame_probe
install_copy_mark / mark_probe_id / install_stage_marks   ← 执行流取证
ct_hook (CreateThread)  渲染线程 idle + 握手模拟
install_va_hook / install_raise_hook / install_msgbox_hooks
```

关键全局/结构（读代码时对照）：

- 引擎 DB：entry stride `0x1C` @ `0x239B120`，bucket 表 `0x1E2D338`，ready = `entry+0x11 & 5`；
  type-0xA 名字在 header+0x30，type-0x5 在 header+0x10；93 项技术集表 `0xD63D38..0xD64020`。
- 渲染握手：主线程在 `0x7EC9B0` 等 `[0x10BA354] != 0`，循环里 `Sleep(1)` 并记录
  `"wait renderer"`（字符串 `0xD64B68`，经 `0x66D930`）。
- 渲染上下文单例：`[0x19689C4]`（会被运行时写成不可读值，见 §7.2）。
- 引擎主循环：`0x4F9240`；`Com_Frame` VA `0x4FEA20`；`Com_Init` VA `0x4FCEE0`
  （`README.md` 里写的是 RVA：`0xFEA20`/`0xFCEE0`，加 0x400000 即上面的 VA）。

---

## 6. 为什么现在还不是服务器（务必先理解）

对合并镜像全文件扫描：`com_dedicated` / `sv_dedicated` / 独立 `dedicated\0` 全部 **0 命中**；
只有 `server_hardware_*_dedicated` 遥测字符串。**这是一份纯客户端构建**，
`+set dedicated 1` 不改变启动路径（实测无效果）。

因此当前跑起来的是**无头客户端主循环**：它不会自动 `SV_Init`，不会绑 28960。
要变成真服务器，路线只有：

1. 宿主自己实现服务端（参考 `CODOL-Combat-Server-v0.1` / `CODOL_SERVER_319_20261021`
   已验证的 UDP 28960 协议），把引擎当作渲染/资源/物理库使用；或
2. 在引擎里找到可用的 `SV_*` / Netchan 入口，由宿主在主循环里主动调用，
   不依赖不存在的 dedicated 分支。

---

## 7. 本轮关键机制（改代码前必须知道）

### 7.1 窗口与显示（已解决，别退化）

- `CreateWindowExA` 钩子去掉 `WS_VISIBLE`，建窗后 `SW_HIDE`；
- 但引擎随后走 **win32u** 重新显示，所以还必须钩：
  `NtUserShowWindow`(0xCA8454)→SW_HIDE、`NtUserSetWindowPos`(0xCA83F8)→去 SHOWWINDOW、
  `ChangeDisplaySettingsA`(0xCA847C)→返回 0、`SetWindowLongA`(0xCA8484)→去 WS_VISIBLE。
- 启动日志必须出现：
  `[probe] wnd hooks: ... ntShow=1 ntPos=1 chgDisp=1 setLong=1`
- 验证：运行 20s 后 EnumWindows（按 PID）应看到 `CODO visible=False`。

### 7.2 渲染上下文 `[0x19689C4]`（写入者已定位，容错仍保留）

- 现象：`0xC07176` `mov eax,[esi]` AV，`[0x19689C4]` 曾出现 `0x51038CF2`/`0xF08AA9DA` 等值。
- **写入者**：`0xC08330`（循环，写入点 `0xC08379: mov [edi-4],eax`）。它按组调用
  设备 vtable `[ecx+0x1D8]`（索引 118 = `CreateQuery`，参数 `(this, 9, &out)`），
  把 `(result<0 ? 0 : out)` 存进 `0x19689C0/0x19689C4`。实测正常值是宿主假 query
  对象 `0x0EA46644`；异常值属非确定性，未再稳定复现。
- 抓取方法：`0x01968000` 页写保护 + VEH 单步（`OL_NOWATCH_1968` 可关），日志 tag
  `[watch19689C4]`，含 `insn=` 与 `writes=`。
- 现有 VEH 容错仍保留：清零 `[0x19689C4]`、`Esp+=8`（丢弃 0xC0715B/0xC07163 的两个参数）、
  `Eip=0xC070CC`（函数自己的无上下文返回路径）。
- 清理函数 `0xC083A0` 只把数组清 0，不是创建者。

### 7.3 渲染握手模拟（让 Com_Init 能走完的关键）

- 引擎创建渲染线程（body `0xBE23F0`），主线程随后等 `[0x10BA354]`；
- `ct_hook` 把渲染线程替换成 `idle_thread_body`，后者每 1ms 置 `[0x10BA354]=1`；
- WinMain 之前也会先置一次（`OL_KEEPRENDER` 未设置时）。
- 为什么不让真渲染线程跑：`OL_KEEPRENDER=1` 会在 `R_InitDefaultMaterials` 之后
  以空文件名加载失败（`WIN_FILE_NOT_FOUND`，message box 文本“无法找到文件''。”）→ `exit(-1)`。
- 启动地图/zone 加载后若出现新的 `"wait renderer"` 等待，沿用 `install_sleep_probe` 定位 +
  同样的模拟思路。

### 7.4 假 D3D9 的硬性要求（错一个就崩）

- 能力表 `0xD69EA8` stride 0x14：fatal 项要求 `Caps2&0x20000000`、`DevCaps&0x8000`、
  `DevCaps2&1`、`StretchRectFilterCaps&1`；显示模式 ≥1024x720（用 1920x1080）。
- 引擎实测 vtable 布局：`CreateDeviceEx` 在 IDirect3D9Ex 索引 20（+0x50），不是新 SDK 的 21。
- D3D9 的 `Create*` 带 `pSharedHandle`：CreateTexture/RenderTarget/DepthStencilSurface 各 8 参数，
  OffscreenPlainSurface 6 参数，VertexBuffer/IndexBuffer 6 参数。
  **stdcall 参数个数错 1 个 = 栈错位 = ret 到野地址**。
- 假对象的 vtable 顺序以 `src\ol_null_d3d9_vt.h` 为准（从 SDK 头生成 + 引擎实测校正）。
- `LockRect` 必须填 `D3DLOCKED_RECT.pBits`（纹理 idx19、surface idx9、VB idx11）。
- 改动假对象后重新生成：`python -I tools\_gen_null_d3d9.py`（产物是 `ol_null_d3d9_vt.h`）。

### 7.5 IAT 与空桩

- `ol_iat_table.h` 的 `kEngineIat` 绑定真实 API；未绑定的槽在启动时被写成
  `xor eax,eax; ret` 桩。**stdcall 函数不清理栈**，调用后会 ret 到栈上数据
  （历史上 0x19C1C0 的 ret-to-stack 就是 `PeekMessageA` 未绑定导致的）。
- 遇到“ret 到栈/野 EIP”，先查是不是某个未绑定槽（`--probe` 日志的 `[slot ...]` 就是命中记录）。
- 注意 `ol_iat_table.h` 里的 `OL_ENGINE_IAT_COUNT` 是手写常量，改表后要同步
  （更稳的做法是改成 `sizeof(kEngineIat)/sizeof(kEngineIat[0])`）。

### 7.6 资产 DB 合成

- 引擎需要默认材质/技术集但磁盘 zone 里没有对应条目：`ol_bootstrap_white` 合成
  `$white/$black/...` 10 个 type-0xA + `$default` type-0x5 + 93 个技术集（表 `0xD63D38`）；
- 非 IFS-worker 线程 DB miss 由 `install_db_miss_null_patch` 直接返回 NULL（0x49CFDB `jne`→`jmp`）；
- 缺技术集不 Com_Error：`install_technique_null_tolerance`（0xBD9C7E `75 11`→`EB 11`）。

### 7.7 其它易踩坑

- `engine_319_clean.bin` 与合并后 exe 都必须落在 0x400000；任何占用该地址的进程会让加载失败。
- 不要在“沙箱副本/受控目录”里验证，必须在完整游戏体 `COD OL` 下测试（资产/zone 依赖）。
- 探针偶尔会留下孤儿进程：测试结束用 `Get-Process codol_dedi` 检查并 `Stop-Process`。
- 大日志（10–20 MB）不要整份读；用 `Select-String` 按 tag 过滤：
  `[stage] [fault] [livefault] [sleepcaller] [createthread] [wndclass] [pf] [msgbox] [engine] exit`。
- 安全边界：不做登录绕过/反作弊规避；未经授权不启动真实客户端做“活体验证”；
  不修改冻结链工程（`CODOL_FIXED_CHAIN_LOCAL` 等）。

---

## 8. 下一步建议（按优先级，2026-12-03 更新）

1. **查 zone 解析进入渲染器回调后的阻塞**（当前直接卡点）。
   状态：IFS worker 在栈 `0xBD148C ← 0xBD240A ← 0xBD5161 ← 0xBD28BA ← 0xBCD5A8
   ← 0xBCF4D3 ← 0xBC88EB ← 0x483AE4 ← 0x483BB3 ← 0x483ED8` 里；
   异步读取的 `code_post_gfx_mp.ff` 数据在 OS 层已完成，BA8 也始终 signaled。
   下一步：给 `0x483AE4/0x483ED8` 与 `0xBDxxxx` 链加 stage/计数，确认是死循环、
   等渲染线程，还是走了需要真实 D3D 的上传路径；服务端可考虑跳过纹理/渲染回调。
   目标：`[frame] Com_Frame n` 持续递增。粗暴 SetEvent 已否证（§4.1）。
2. **服务端化**：
   - 评估在宿主中直接调用引擎的 `SV_*` 初始化（先在镜像里定位 `SV_Init`/`SV_Startup` 类函数）；
   - 网络层复用已验证的 28960 协议实现，与引擎解耦。
3. **帧循环推进验证**：`[frame] Com_Frame n=` 探针已装（VA 0x4FEA20，每 300 帧一记）；
   修完 `0xBECB10` 后用它确认帧率。
4. **地图/zone**：一旦触发地图加载，预计出现新的等待点（渲染握手/IFS）；用 `sleep_probe` 定位。
5. **`[0x19689C4]`**：写入者已定位（§7.2），确认异常值不再复现后可移除 VEH 容错。
6. **收尾**：宿主改 GUI 子系统（去掉控制台窗口）；`OL_ENGINE_IAT_COUNT` 改为编译期计算；
   清理 `build/` 下 100+ MB 的旧探针日志。

---

## 9. 接手后的第一步自检清单

```powershell
# 1) 构建
cmd /c tools\rebuild.cmd            # 期望 BUILD_AND_MERGE_OK
(Get-Item build\bin\codol_dedi.exe).Length   # 期望 241537024

# 2) 无头运行 45s（工作目录必须是 COD OL）
#    OL_FIXA=1 OL_NOMODAL=1, 参数 --probe, stdout 重定向到文件

# 3) 验证
Select-String build\probe_xxx.txt -Pattern "wnd hooks"        # ntShow/ntPos/chgDisp/setLong 均为 1
Select-String build\probe_xxx.txt -Pattern "reached VA 0x004FDA08"   # 必须有
Select-String build\probe_xxx.txt -Pattern "reached VA 0x004FD98B"   # 必须有
# 统计 Com_Init 之后：[fault]/[livefault]/[engine] exit/[msgbox] 应为 0
# EnumWindows: CODO visible=False
# netstat -ano: 预期没有 28960（当前状态）

# 4) 帧循环实验（OL_SKIP_UI=1 重跑）
Select-String build\probe_skipui.txt -Pattern "reached VA 0x0077FA04"  # 必须有
Select-String build\probe_skipui.txt -Pattern "^\[frame\]"           # 期望 n 递增；当前停在 n=1
```

如果 `0x4FDA08` 没出现：先看 `[sleepcaller]`（是否又停在 render 握手）、
再看 `[livefault]` 与 `[pf]`/`[msgbox]` 的最后一条。

---

## 10. 参考资料

- `README.md` — 镜像来源、节布局、入口链、历史下一步
- `analysis\headless_bringup_20261203\HEADLESS_BRINGUP_REPORT.md` — 本轮完整报告
- `analysis\headless_bringup_20261203\EVIDENCE_EXCERPTS.txt` — 可核对的日志摘录
- `analysis\A2_A5\`、`analysis\M1_M2\`、`analysis\offline_resolve\` — 早期 IAT/入口/离线解析分析
- `build\probe_*.txt` — 原始运行日志（保留未删）

---

## 11. 2026-12-04 下半场进展：zone 加载打通 + SV 状态 3 游戏帧

### 11.1 zone 加载崩溃的真实根因（已修）

三层证据见 `analysis/headless_bringup_20261203/MAP_ZONE_WORKFLOW_RESULT.md` 与
工作流 `wf_25b91259-2c1`：

- 真正的引擎故障是 `0xC42847`（`memcpy` 0xC427F0 的 `rep movsd`），
  调用点 `0xBE89AA`（DXT 贴图行拷贝 0xBE8900），目标地址越过
  `com_memory` 对象（例：0x26750000 上只 commit 0xC000，写入 0x2675CA00）。
- 之前的 `0xEA11637` / `0xEA04FF2` 全是宿主 VEH 的 EBP 回溯器把数据指针
  当帧指针解引用——是诊断自伤，不是引擎调用宿主。
- `[backing] FAIL 0x1E7` 的原因：`com_memory`（0x767FB0）按对象精确大小
  `MEM_RESERVE`，64KB 槽的尾巴是 MEM_FREE；显式 `MEM_RESERVE` 必须 64KB
  对齐，4KB `MEM_COMMIT` 落在未预留尾巴上必然失败。

**修复（src/ol_probe.c `va_hook`）**：对引擎 base=0 的
`MEM_RESERVE`（不含 COMMIT）且 `size < 0x10000` 的请求，向上取整到 0x10000。
返回地址不变（base=0 系统分配同一 granule），尾巴变成 MEM_RESERVE，
VEH 的 4KB commit 回退即可成功。

**修复（`write_mark`）**：每个 site 只记录前 8 次，去掉 WinMain 循环每帧
数千行的 stage 洪水（之前一次 120s 运行产生 598MB 日志）。

**修复（VEH op==8 新增 `[badcall2]`）**：执行目标是
0x10000000..0x60000000 且页面未 commit 的烘焙函数指针（zone 异步 IFS
worker 实测 0x1D6EB8B8 / 0x1D879F1C）时，按 `[badcall]` 同样方式
弹出返回地址、eax=0、跳过调用。修复前该 fault 会让进程直接 AV 退出
（exit -1073741819）。

### 11.2 结果（证据日志）

| 项 | 证据 |
|---|---|
| zone 加载无 FAIL | `build/probe_zone_resv_0.txt`：`[backing] mapped` 51 次，`FAIL` 0 次 |
| SV_Map / G_InitGame / spawn | `[svdrive] host: SV_Map returned`，实体数 `[0x82E13A4]=0x12`（18） |
| GSC/资产管线启动 | `[ifsopen] type=0x24 path=maps/mp/mp_firingrange_fx.gsc`，`soundaliases/channels.def` |
| SV 状态 3 游戏帧分支 | `build/probe_state3_3.out`：`sv8=3`，`[svrun] frames=3584`，120s 无致命 fault |
| 假客户端 + 输入驱动（状态 3 内） | `build/probe_state3_cli_1.out`：`[svrun] frames=2560 e1=(0.0 20480.0 40960.0)`，严格 = n*8 / n*16 |

状态机：`0x618B29` 读 `[[0xC73425C]+0xC]`（dvar '2117' +0xC）；
1/2/4/5/6/7/8/9/10 → `0x618EFC`（仅构造 0x90 playerState + 0x304 clientState 快照）；
**3 → 0x618B86 才是游戏分支**：逐实体 0x619E90 → 0x616990 →
0x61D1A0/0x61D100 → 0x620700 → 逐客户端 0x620660 → 0x75CDE0（发包骨架）。
宿主用 `OL_SV_STATE=3` 强制进入该分支（默认仍为 1）。

### 11.3 还没做的（按用户优先级）

1. 证明 GSC 真正执行（脚本运行时/think 回调），目前只证明脚本资产被取用。
2. usercmd 队列路径 `0x61F8E0`（目前走的是无命令 `0x61FAD0`）。
3. BSP/ClipMap 碰撞与 world geometry；武器/伤害。
4. `[badcall2]` 每次运行约 2800 次（目标 0x1D879F1C），说明有个每帧
   组件在调烘焙指针；需要定位并做成永久桩，否则快照/网络层会被拖累。

复现命令（完整游戏体目录，`--probe` 必带）：

```powershell
$env:OL_FIXA='1';$env:OL_NOMODAL='1';$env:OL_NO_TRACE='1';$env:OL_SKIP_UI='1'
$env:OL_SVDRIVE='1';$env:OL_NO_CFRAME='1';$env:OL_SV_ZONE='1';$env:OL_SV_TICK='1'
$env:OL_SV_STATE='3'                       # 游戏帧分支
$env:OL_SV_FAKECLI='1';$env:OL_FAKE_DRIVE='1'
$env:OL_PROBE_LOG='...\build\probe_x.txt'
```

---

## 12. 2026-12-04 夜：think 编码修复、GSC 定论、地图 fastfile 版本门

### 12.1 think 指针编码（已修，逐帧实测）

引擎解码 `fn_B = lea(g+0x18) ^ [g+0x1C] ^ [0xE60B38]`（0x61FBB1，初始化
0x61F897）。旧宿主写 `[g+0x1C]=ret8^key38`、`[g+0x18]=0` 解出的不是 ret8，
而是野地址 0x1D6Exxxx/0x1D879F1C —— 这就是每 run ~2800 次 `[badcall2]` 的真因。
正确：`[g+0x1C] = stub ^ (g+0x18) ^ key38`。
修复后 `ol_think_stub` 计数 == 帧数，badcall2 = 0。

### 12.2 输入模型更正（workflow wf_b9b871b1-470）

- `slot+0x18` 是 1-based 槽位引用（双人角度源），不是 usercmd 索引。
- `gentity+0x30/34/38` 是视角角度（度），不是 origin；+0x30 恒 0，
  +0x34<-slot+4，+0x38<-slot+8，0x7679D0 乘 π/180。
- 引擎没有 usercmd ring 喂 0x61F8E0/0x61FAD0；14B 抓包 body 掩码后
  opcode=3，零命令。
- `[0x82E13A4]=18` 是 client/slot 数，不是实体数。

### 12.3 GSC

脚本块 0x748000-0x74E100；程序缓冲 count [0x7AA4174]、head [0x7AA4170]、
值计数 [0x7A5E8B8]。静态无解释器消费者；实测 SV_Map 后
`prog_count=0 head=0x7AA477C values=2 ready=1`。
**GSC 在本构建只编译不执行**（gametype 逻辑需宿主自建）。

### 12.4 ClipMap 与地图 fastfile 版本门

- cm = 0x77E1C00；当前 brushes/nodes/models 是 dump 残留野指针（未 commit）。
- 0x45680F 现由 `ol_cm_wrap`（naked）强制 arg1 为
  `maps/mp/mp_firingrange.d3dbsp` 后尾调 0x662D90；但 DB 查找 NULL →
  0x662E58 空指针 rep movsd（VEH 有 `[cmload]` 日志并跳到 0x662E82）。
- 根因：0x49ED40('mp_firingrange') 打开 main\mp_firingrange.ff 后，
  0x483E38 版本检查失败：`284 %s %d %d` = (mp_firingrange, 0x94C223FB, 0x1CD)。
  0x94C223FB 恰为文件偏移 0x40000 的 4 字节；code_post_gfx_mp/common_mp
  同样有 0x40000 数据却能加载。
- 0x49E160({name,1,0},n,0) 不会注册地图 zone（zone 表只有 Com_Init 的 17 项）；
  0x49F180 返回布尔(AL)，不是槽索引。
- 新 env：`OL_SV_ZONELOAD`（直接调 0x49ED40）、`OL_SV_ZONE_EXTRA`（逗号分隔
  额外 zone）、`OL_SV_CLIP`（强制 BSP 路径 + cm 字段转储）。

### 12.5 下一步

1. 按 workflow `wf_8f93ccf8-7da` 的结论解决 fastfile 版本门
   （0x40000 块 / IIPS 补丁 / 解密），让 col_map_mp 在 DB 中可解析。
2. 成功后校验 cm+0x4C/0x54/0x58/0x90/0x94 非零且指针可读，
   再接入 0x6659F0 / 0x46E740 做碰撞。
3. think 回调已可被每帧调用——可在 stub 中实现宿主侧移动/输入应用。

### 12.6 突破（2026-12-04 深夜）：zone 经引擎 IFS worker 加载成功

- 关键：zone 解析必须在 IFS worker（body 0x49F2E0）上跑。直接在主/宿主线程调
  `0x49ED40` 会与共享的 0x40000 分块读取器串块（版本读落到 chunk#1）；
  挂起 worker 则死锁在 WaitForSingleObject。
- 请求队列：表 `0x1D06440`，步长 `0x44`（`+0` 内联名[0x40]，`+0x40` 类型 u32），
  计数 `0x239B11C`，唤醒事件 `0x7886B9C`；worker 循环 Wait→0x499560→0x49F280
  →对每条目 `0x49ED40(name,type)`。
- 宿主开关 `OL_SV_ZONEQUEUE=1`：写表/计数/SetEvent；实测 350ms 消费，
  `0x49F180('mp_firingrange')` 550ms 返回 1，zone 表 17→18，
  `zone[17] slot=18 'mp_firingrange'`。
- `OL_SV_POKE=1`：每 50ms SetEvent(0x7886B9C/0x7887040)，让 SV_Map 内
  DB/IFS 加载继续。
- 新卡点：SV_Map 进入真实世界装载（大量 *_c.iwi/*_n.iwi IFS 打开、DXT 解码
  fault、最终未处理 AV）。下一步补 0x456510 渲染器/材质 skip，或把 SV_Map
  移到主线程（现跑在 render 替换出的 idle 线程）。
- 证据：`build/probe_queue_0/1/2.out|txt`。

### 12.7 P0/P1 达成：SV_Map 返回、cm 可用、leafnum 有效

- `0x456510` 追加 skip：0x456789(0x60E4E0)、0x456795(0xBD9C00)、
  0x4567A6(0xBE9030)、0x456844(fx_map)、0x4568C1(0x451BD0)；
  0x45680F 仍走 ol_cm_wrap，0x456814(0x669A40) 暂仍 NOP。
- 队列加载 mp_firingrange 后调用 `0x49F4D0(slot,1)` 完成 per-zone 终结
  （0x49E160 的 mask 在 entry+8，宿主不能直接用集加载器）。
- VEH：`EIP==0x4888CC && Eax<0x10000 → Eip=0x4888EB`（zone 块表坏条目）。
- 实测（`build/probe_p0_0.*`、`probe_p1_3.*`）：
  `col_map(0x0F)=0x02810380`；`SV_Map returned`；
  `cm brushN=2159 nodeN=2163 leafN=2235 subN=71`，指针可读；
  `CM_PointLeafnum`：leaf(0,0,0)=1986、leaf(100,100,100)=1966。
- 真实 entity lump：zone 加载后 level+4 指向真实实体串（`{` 开头）。
  宿主默认使用真实 lump（`OL_FORCE_LUMP` 可强制假 lump）。真实 lump 目前
  在 G_InitGame 后 `[0x77E7D28]` 变 0 → 0x617176/0x7669A6 AV；假 lump 可绕过。
  **下一步：查 G_InitGame 为何清零 0x77E7D28（world 对象创建），修好后启用真实实体表。**

### 12.8 真实 entity lump + P1 leafnum 实测

- 宿主默认使用真实地图实体串（`level+4`，`build/probe_real_0/1.*`）；
  `OL_FORCE_LUMP=1` 仍可强制假 lump。
- VEH 兜底 `0x7669A6`（`[0x77E7D28]==0` → host `g_world_vec+0x48`，修 Ecx/Edx）；
  复跑未再触发。
- `CM_PointLeafnum` 实测：leaf(355,1371,0)=1269、leaf(872,996,-12)=1287、
  leaf(0,0,0)=1986 —— 真实出生点有效。P1 的 leafnum 判据通过。
- 下一步：`CM_BoxTrace`（impl 0x6690A0 / 包裹 0x46E740）在出生点向下扫玩家盒，
  应命中地板；随后进入 P2（引擎 PMoveSingle/Pmove + usercmd 位流）。

### 12.9 P1 通过 / P2 首步通过；world-load 偶发崩溃待稳定

**P1（CM trace）**：公开入口 `0x46E780`（6 栈参 + ECX=end + EDX=minsmaxs），
trace_t 布局已知（+0 frac/+4..C normal/+0x10 surf/+0x14 contents/
+0x24 solid/+0x25 allsolid/+0x26 walkable），mask=0x02814011。
`0x6690A0` 在 0x6693A1 读 `fs:[0x2c]->slot0->+0x10`，**必须主线程调用**。
宿主实现 0x77FA04 copy-mark → `mark_probe_id` 主线程派发 `ol_run_trace`。
实测：`frac=0.1865 n=(0.18 0.09 0.98) solid=0/0/1`（(355,1371) 向下扫，命中地板）。

**P2（引擎 Pmove）**：pmove_t 0x12C / ps 偏移/PmoveSingle 配方见工作流
`wf_eec0cbec-709`；关键：视角角在 `ps+0x160/0x164/0x168`，pm_type=5，
编码 `ps+0x24 = F ^ (ps+0x20) ^ 0xFFFFFFFF`（宿主 `ol_av_stub` 写 (1,0,0)）。
实测一步：`from=(355,1371,0) to=(355.39,1371.00,1.30) vel=(24.32,0,81.41)`。
64 步连续测试被 world-load 偶发崩溃（0x483398 或 0x6693A1）打断；fake/real
lump 均会偶发。TLS 复制到 idle 线程会引入 0x483398，已回退（仅主线程派发）。

**下一步**：按工作流 Task C 把 SV_Map 移到主线程（0x77FA04 hook + 状态迁移），
消除 world-load 的线程/时序不确定性；随后 P2 连续 64 步 + 撞墙验证。

### 12.10 P0/P1/P2 全部通过：主线程 SV_Map + 640 步 pmove 撞墙（2026-12-04）

- `OL_SV_MAIN=1`：SV_Map 在 WinMain 线程（mark 0x77FA04）执行，稳定
  `[svmain] main-thread SV_Map returned`；`col_map_mp=0x02810380`，
  cm 2159/2163/2235/71。stub_holder 扩到 0x100 字节（0x4888B0 的 49-dword
  technique 走查窗口全零）后 0x483398 不再致命；TLS 恢复到 idle 线程保留。
- 新坑：`ol_sv_map_main` 本身跑在主线程，CM trace/Pmove 探测若仍走
  “投递 g_trace_req/g_pmove_req + Sleep 等待”会自等 3s 超时。新增
  `g_in_svmain`，探测在 SV_Map 内直接内联执行。
- P1：`[cmtrace3] frac=0.1865 n=(0.18 0.09 0.98) solid=0/0/1`（命中地板）。
- P2：`[pmwall] +X sweep frac=0.1517 hitx=976.5`；640×16ms PMoveSingle：
  355,1371,32 → 加速到 maxspeed 190 → 撞墙滑移 → i≥591 原点恒定
  (1020.05,1441.95,79.87)、vel≈0、forwardmove 仍 127 ⇒ 输入→位移→撞墙闭环。
- 证据：`build/probe_pmfix_9.out`（64 步）、`probe_pmfix_10.out`（640 步）。
- 下一步（P3）：把 `CODOL_SERVER_319_20261021` 的 usercmd 位流解码接进来，
  用真实 usercmd 字段驱动 pmove（取代当前的 forwardmove=127 常量）；
  之后 P4 武器/伤害、P5 宿主 gametype、P6 EntityState 快照面。

### 12.11 稳定性根因：AV 密钥轮换 + world 指针；P3 usercmd 接入（2026-12-04）

**非确定性崩溃根因（已修）**：`ps+0x24` 的 AngleVectors 指针按
`target = (ps+0x20) ^ [ps+0x24] ^ [0xE60B78]` 解码（PM_Friction 0x414853、
PMoveSingle 0x41CBBC 等 260+ 处）。`[0xE60B78]` 是**每次启动随机轮换**的
密钥（写者 0x401101..0x401107，镜像初值 0xFFFFFFFF）。旧编码写死
0xFFFFFFFF，密钥轮换后调用即跳野地址（section 2 数据，0xC000001D /
0xC0000005，EIP 每次不同）。修法：编码时读当前 `[0xE60B78]`，并在
每个 PMoveSingle 前重编码。4/4 运行稳定，key 每次不同。

**world 指针**：`SV_InitGameProgs` 尾段读 `[0x77E7D28]` 后解引用
`+0x48/+0x54`（0x7669A0/0x764D20）。镜像里世界创建用 dump 期烘焙指针
0x0EA4CF38。宿主在 SV_Map 前把 `[0x77E7D28]` 指向零初始化 `g_world_vec`
(0x2000B)；配合密钥修复后 4/4 通过。

**P3 usercmd**：
- 新文件 `src/ol_usercmd.c/.h`（参考解码器移植）；`OL_USERCMD_TEST` 对
  `CODOL_SERVER_319_20261021/tools/cases.txt` 600 例 **0 mismatch**。
- `tools/gen_usercmd_stream.py` 生成 walk0/walk/turn/reliable 流；
  `OL_PM_CMDFILE`+`OL_PM_KEY` 解码后逐 cmd 驱动 PMoveSingle。
- `ol_av_stub` 已实现真实 AngleVectors 数学；角度已送达引擎
  （[avstub] yaw 90→264°），但 wishdir 仍未转向（y 恒 0）——下一步查
  PMoveSingle 内 wishvel 的实际角度来源。
- 证据：`build/probe_key_0..3.out`、`probe_uc_3.out`、`probe_turn_1.out`、
  `probe_long_0.out`。

### 12.12 崩溃工作流裁决 + 转向实验（2026-12-04）

工作流 `wf_feea98e3-8ae`（6 agent，4 调查 + 对抗校验）要点（按事后实验校正）：

- **日志"两个不同镜像"是误报**：sizeof 0x0E659000 vs 0x0E65A000 是宿主段增长
  （每次加 host 代码/全局就变），不是两份引擎镜像。
- 0x76B56B 的 6 次致命全部来自**未带标准 env 的运行**（我只设了 OL_PROBE_LOG），
  与 trace wrappers 无因果；带完整 env 后从未复现。
- **真正确认的根因**：
  1. `ps+0x24` AngleVectors 指针的运行时密钥 `[0xE60B78]`（见 12.11）——
     旧 0xFFFFFFFF 编码导致 call 野指针（0xBA687B14/0x7183492C/0x0C448E6D）。
  2. `[0x77E7D28]` 世界对象在镜像初值是 dump 期指针 0x1D73BE8C（不可映射）；
     SV_InitGameProgs 0x617168 读入 ESI 后解引用。宿主已预置 + VEH 同时修
     ESI（0x7669A6 回溯修复，新加）。
- 其他未初始化的 baked 全局（如需更进一步的确定性可考虑，当前未改）：
  `[0x77E7D1C]=1`、`[0x7A5E8A8]=0`（0x6170E8 正常表初始化）、`[0x84ABA7C]=0`
  （0x617352 正常 spawn 分支）、`[0x77E1C98]`/0x3143770-74（level 指针）。
- 稳定基线（最新构建）：完整 env + CM_TEST/PM_TEST + usercmd 流，
  4/4 次到达 pmtest，无致命 fault；"plain"（无探测）3/3。

**转向实验**：`yaw90/yaw180/turn` 流解码正确（[avstub] 收到 90/-180/95..264°），
但引擎 wishdir 仍固定偏 +X（vel x 恒正），说明 PMoveSingle 先用
0x417D10/0x41B000/0x419660 构建 basis，其角度来源不是 ps+0x10 的 float
（我们改 ps+0x10 / pm+8/0xC/0x10 只影响了数值幅度）。下一步需静态定位
basis 构建函数实际读哪个角度字段（候选 ps+0x160 int 角度 / pm cmd 角度
的 short 打包布局），否则"左右转向"不成立。

### 12.13 P3 转向闭环：usercmd 布局 + basis 来源（2026-12-04）

**usercmd_t 实测布局**（pmove_t 内）：`+4 serverTime`、`+8 buttons`、
`+0xC/+0x10/+0x14 = angles[3]`（int，16-bit short-angle 单位）、
`+0x1E/+0x1F forward/right`。宿主旧代码把 angles 放 +8/+0xC/+0x10，导致
yaw 被当 pitch（basis 恒有 85° 俯仰）。已改为正确偏移，`+8` 写 buttons。

**移动 basis 来源**：PMoveSingle 0x41CFCB 调**真实 AngleVectors 0x767890**：
`AngleVectors(ps+0x160, ebp-0x108, ebp-0xfc, ebp-0xf0)` —— ps+0x160/164/168
是 **float 度**（pitch/yaw/roll），随后 PM_WalkMove(pm, &basis) 0x41D0A7。
`ps+0xB4..0xBC` 是 float delta_angles；PM_UpdateViewAngles（0x419A20，
caller 0x41AA90←PMoveSingle 0x41CFBC）按 `angles[i]*K + delta[i]` 写入
（K=[0xDE7E58]=360/65536）。宿主每步同时写 pm cmd angles（int）与
ps+0x160（float 度），引擎自行覆盖为规范值。

**混淆 AngleVectors 指针的真实语义**：不是 AngleVectors。所有调用点只检查
返回结构 out[1] 的位（shr 0x1c/0x1e/0x16 后 &1）；bit28 = 跳跃：置位时
PMoveSingle 直接 `ps+0x44 = 81.413`（velocity.z），PM_Friction 再减
81.413。宿主桩现返回全零（不跳）。将来接跳跃时按 cmd.buttons 置 bit28。

**实测**：`OL_PM_BASIS=1` 打印 basis；yaw180 → −X 190u/s（z=0）；
yaw90 → +Y 190u/s；turn 流 yaw 90→264° 走出圆弧
(355,1371)→(286.7,1399.4)，pmtest 通过。`probe_basis_5.out`、`probe_turn_4/5.out`。
之后进程可能在 SV 帧路 0x6185E4 崩（旧问题，与本链无关，下一步查）。

### 12.14 P3 验证 + 0x6185E4 修复（2026-12-04）

- 工作流 wf_2d108063-35a 独立复核并确认 12.13 的结论（basis 唯一写入点
  0x41CFE7/真实 AngleVectors 0x767890；pm+0xC/+0x10/+0x14 为 cmd.angles；
  0x419A20 按 360/65536 + delta_angles 换算；ps 直接写会被 PM_ClampAngles
  覆盖）。转向代码与验证配方一致。
- 640 步转向 soak 通过（probe_turn_6.out）。
- **0x6185E4 修复**：0x618570 里 `ecx=[0x84ABB14]`（镜像初值 0x397D4FD0，
  dump 期堆指针）→ `call 0xB9A0F0`（lea eax,[ecx+0xD8]）→ `mov edx,[eax+0x20]`
  崩溃。宿主启动补丁阶段清零 0x84ABB14/0x84ABB08 后，60s plain soak
  （state 3）跑到 1792 帧无 0x6185E4（probe_svfix_0.out）。
- 仍未闭环：0xC42847（rep movsd，lmark 0x4FDA08，~50 次/轮，均被 VEH 吞掉）
  与 0xC53388 属背景噪声，待 svframe 工作流结论。

### 12.15 svframe 工作流裁决（0x6185E4）+ 额外 DW 指针（2026-12-04）

工作流 wf_68c4a829-b41 逐项确认：
- [0x84ABB14]=0x397D4FD0 是 **Demonware logon/party 单例**（构造器 0xB99090 /
  vtable 0xD5A1F8，由 DW 状态机 0x7F2B90 创建，且其"非空则复用"分支会让
  dump 指针存活）。0x618570（party 头部骨骼记录更新）每帧经
  SV_RunFrame 0x617904 → 0x6193E0 → 0x618570 执行，读 [obj+0xF8]/[obj+0xFC]。
- 修复即 12.14 的 `[0x84ABB14]=0`（两者为 0 时函数在 0x6185DD 直接跳过）。
  另需清 0x84ABA70/0x84ABA74（同族 dump 指针 0x397D3488/0x397D3700）。
- 0x6178F7 的 NOP 只关掉 0x5722B0，未关 0x617904（本次已用清零法而非 NOP）。

实测：90s soak（全 env + 640 步 pmove 测试）存活 2560+ SV 帧，
0x6185E4 消失；残余 0xC42847（51 次，均被 VEH 吞掉，lmark 0x4FDA08）与
0xC53388（1 次），属背景噪声。证据 `build/probe_svfix_2.out`。

### 12.16 宿主 gametype 内核（P5 起步）

新增 `src/ol_game.c/.h`（引擎无关）：比赛状态/玩家表/出生与重生计时/伤害与
击杀记账；`OL_GAME_TEST=1 --probe` 自测（join/两段伤害/重生时机）PASS。
地图 entity lump 解析（`ol_entity_lump_spawns`）：mp_firingrange 真实 lump
184786B 解出 2 个 info_player 出生点，首个 (355,1371,0)；解析结果已灌入
ol_game（`ol_game_set_spawns`）。证据 `build/probe_regress_0.out`。

### 12.17 工作流 wf_30db2881-846 的 P4–P6 计划（已产出，逐步执行）

关键结论（4 个调查 agent + 架构 agent）：
- 武器：fire=buttons bit0，reload=0x10，sprint=0x2，ADS=0x800；每条 usercmd
  最多一发，fire_ms 冷却、半自动边沿检测；换弹双计时器（weapon_time 动画 /
  weapon_delay 转运点），事件 0x24/0x19/0x1A；参考实现 equipment.c 已移植为
  `src/ol_equip.c/.h`（OL_EQUIP_TEST 通过全部 9 组参照断言）。
- 快照：0x5AD350/0x6782A0/0x678110 是 demo 录制器，不能用于网络；EntityState
  0x118B，字段表 0xDA9330[24]（eType1→0xDA4BF8，63 项）；origin codec
  (-83/-82/-81) 把**字段地址**异或进载荷（同进程 demo 可逆），网络可逆性
  未知（高风险，P7 前必须用真客户端验证）；0x66E7F0 是干净 BitWriter 原语。
- gametype：引擎无 G_RunFrame；SV_Frame 状态 3 只是快照骨架。gametype 必须
  宿主侧实现（已新增 `src/ol_game.c/.h`，OL_GAME_TEST PASS）。
- 计划步骤：P4.1 weapondef 六档伤害曲线 → P4.2 combat 管道 → P4.3 每命令
  fire/reload tick → P4.4 命中几何（眼位射线 + AABB + CM 遮挡）→ P5.1
  每客户端 input→PMove→状态回写 → P6 快照序列化。

本轮已落地的实现：
- `src/ol_weapon.c/.h`（默认武器 106/309/1157/1158/317 的距离-伤害表）。
- ol_probe 的 pmove 循环接入 equip：`[equip] fire t=… clip=…` +
  `[fire] eye/dir/frac/normal/surface/hit/dist/dmg`，实测 ak47 以 96ms 节奏
  开火、命中 x≈988 的墙、dist=633、dmg=41（probe_fire_1.out）。
  （注：直接 trace 与实体伤害尚未做，P4.4 再补。）

### 12.18 P4.1/P4.2/P4.4 + P5.1 宿主内核落地（2026-12-04）

新增模块（全部引擎无关、可离线自测）：
- `src/ol_weapondefs.c/.h` + `ol_weapondefs_firingrange.inc`（从参考逐字节拷贝）：
  游戏稀疏六档伤害曲线（零档继承上一档、末档无硬截断）、20 项命中部位表；
  host_extra 补充 ak47ssblack/csg12sscny/vector（fixture 数值）。
  `OL_WEAPON_TEST` PASS（对照 test_weapondefs 的 m4/ak/mp5 数值）。
- `src/ol_combat.c/.h`：伤害管道（可伤害判定/盾牌格挡/最小 1 点/护甲
  round-half-up/血量钳 0/击杀），击杀记账复用 ol_game_damage。
  `OL_COMBAT_TEST` PASS。
- `src/ol_fire.c/.h`：射线 vs 玩家 AABB（±15, 0..72）+ CM 遮挡距离 +
  命中部位（>64 头 / >32 躯干 / 腿）。`OL_FIRE_TEST` PASS。
- `src/ol_server.c/.h`：服务器编排——按 cmd 去重（时间严格递增）、
  elapsed 钳 0..200、equip 状态机、视角更新、PMove 结果回写、
  `ol_server_fire` 走 CM 距离+AABB+combat。`OL_SERVER_TEST` PASS
  （6 发 3 中击杀、弹药递减、重复 cmd 丢弃）。
- 引擎内 `OL_HIT_TEST`（CM_TEST 块内，主线程）：目标 600 → dist 230、
  loc=躯干、45 伤害、hp 100→55；墙后目标被 CM 遮挡 → 不命中。
- 引擎内 `OL_LOOP_TEST`（pmove 循环内，主线程）：客户端 0 出生点 +
  假人客户端 1 于 (600,1371,32)，fire.bin 驱动；日志 `[loop] fire …`
  显示 3 发击杀（vhp 55→10→0，attacker kills=1），后续射击因目标死亡
  不再命中；`[loop] i=…` 显示服务器玩家状态与 PMove 同步。
  证据 `build/probe_loop_0.out`、`probe_hit_1.out`。

下一步（剩余 P5/P6）：
1. P5.1 收尾：把 OL_LOOP_TEST 的服务器状态提升为常驻（主线程请求队列
   由 idle SV tick 驱动），加入重生 tick（ol_game_tick → 重置 ps 到出生点）。
2. P6：EntityState 0x118 序列化（eType1 字段表 0xDA4BF8）与 playerState
   29/29 字段序（golden totalBits=497）先行离线验证；origin codec 地址
   异或问题在接网络前必须先解。

### 12.19 P5.1 完成：常驻 live 服务器循环（2026-12-04）

`OL_LIVE=1`（可加 `OL_LIVE_DUMMY=1`）：
- SV_Map 后 `ol_live_start()` 解码命令流（`OL_PM_CMDFILE`+`OL_PM_KEY`），
  初始化 `ol_server_t`（client0=出生点、可选假人 client1 于 600,1371,32），
  为 client0 建 ps/pm 并置 pm_type=5/gravity/maxspeed。
- idle SV tick（stick%16==0）置 `g_live_req`；主线程 mark 0x77FA04 的
  `ol_live_step()` 每次处理 1 条 cmd：去重/elapsed/equip → 开火（CM 遮挡
  距离 + ol_server_fire 伤害）→ 写 pm cmd 字段与 ps float 角度 → PMoveSingle
  （live av key）→ 回写 ol_server/ol_game → ol_game_set_now/ol_game_tick，
  重生按客户端分别处理（修掉了把 client1 重生误报成 client0 的问题）。
- 实测（probe_live_2.out）：fire.bin 下 3 发击杀假人（vhp 55→10→0，
  kills=1），约 3s 后 `[live] respawn client1 at (355 1371 0)`；
  turn.bin 下（probe_live_1.out）客户端沿转向流从 (355,1371) 走到
  墙角 (9.7,977)，896 条命令处理，HP 100 不变。
- 残余：约 768 SV 帧后进程仍会因背景 asset fault（0xBEC967 /
  0xC42847，均在首次 Com_Frame 的客户端路径）退出；OL_NO_CFRAME 只
  NOP 了后续 Com_Frame 调用，首帧仍执行。下一步需把首帧客户端工作也
  去掉（同时保住 0x4FDA08 处 ol_svdrive_setup 的钩子）。

### 12.20 P6 起步：宿主机快照编码器接入（2026-12-04）

- 新增 `src/ol_snapshot.c/.h`：从参考 `CODOL_SERVER_319_20261021/src/battle/
  snapshot.c` 逐字节移植（84 字段干净帧、equip/state/entity 段、
  `snap_blob/snapv/snap_count/b2_mode` 可选外部覆盖文件）。
- `OL_SNAP_TEST=1 --probe` 契约测试 PASS：确定性 84B、opcode=0、
  serverTime LE、首帧 flags 00/08、后续帧 00/04（b1 恒 0 是该编码器设计）。
  注意：2026-10-24 的 125B 黄金向量属于旧 220 字段生成器，不适用于本
  编码器（其自身注释明确 count=84）。
- live 循环已接入：每 8 条命令调用 `codol_snapshot_build`，把
  ol_server 玩家/装备状态转成 `codol_snap_equip_t`，日志
  `[snap] step=… len=87 hdr=000000000010 free=29/90`（probe_snaplive_0.out）。
  网络发送仍冻结（P7）。
- 待办：P6 继续做 entityState 段（eType1 表 0xDA4BF8 / raw 280B 路径）与
  第 2 帧起的 delta 语义核对；origin codec 地址异或问题需真机抓包验证。

### 12.21 工作流裁决：首帧模型更正 + 稳定性实测（2026-12-04）

工作流 wf_16cc3ed2-46a（3 调查 + 对抗校验）结论（重要更正）：
- **0x4FDA08 不在 Com_Frame 里**：它是 `Com_Init_Try_Block`(0x4FD9B0) 中
  `call Com_Init`(0x4FDA03) 的下一条（0x4FDA08），在 WinMain 帧循环/
  任何 Com_Frame 之前。ol_svdrive_setup 的位置本来就是"Com_Init 返回后、
  前端 0x4FD900(0x4FDAC6) 之前"，顺序正确，**不要移动**。
- 真正的客户端路径有三条：(a) 前端 0x4FD900（OL_SKIP_UI 已 NOP 0x4FDAC6）；
  (b) Com_Frame 0x4FEA20（OL_NO_CFRAME NOP 0x77FA64/69）；(c) Com_Init/
  SV_Map 期间的 worker 资产加载。
- 三个背景 fault 均属 (c) 且全部被 VEH 兜住（backing FAIL=0）：
  0xC42847 = DXT 纹理上传的 CRT memcpy（IFS worker, ra 0xBE89AF）；
  0xBEC967 = rendercmds 缓冲 8 字节命令 append（worker, 0xBEC930）；
  0xC53388 = SV_Map/Win_Hunk_Allocate 的 SSE memset（主线程）。
  **它们不会终止进程**；此前"跑一会儿退出"是误判（多为脚本/环境问题）。
- 建议（未实施，非必须）：若要消噪，gate 图像上传 0xBE8C00、预提交
  0x2D300000 rendercmds、64KB 对齐 hunk；**不要** patch Com_Frame 入口。

实测：`tools/run_probe.ps1`（统一环境，避免漏 env）：
- turn.bin + OL_LIVE：60s 存活，1792 SV 帧 / step 1792（probe_live_soak_0）。
- fire.bin + OL_LIVE + DUMMY：60s 存活，1792 SV 帧，kills=1
  （probe_live_soak_2）。live 循环可长期稳定运行。

### 12.22 P4 输入扩展 + 快照 pm_type 覆盖（2026-12-04）

- **冲刺**：引擎 PMove 本身不认 buttons 0x2（walk0/sprint 实测轨迹完全相同）。
  参考实现 sprint 速度=320（walk=190），宿主在 live 每步按
  `(buttons&0x2)&&forward>0 ? 320 : 190` 写 ps+0xB0(maxspeed)。实测
  sprint 流 1 秒 x=659.9（walk 536.0），到墙更快（probe_sprint_1.out）。
- **狙击/开镜**：buttons 0x800 仅影响装备 aim_fraction（ol_equip），
  引擎移动不变。
- **跳跃探查**：PMF_JUMP_HELD 置位点 0x41B897，其入口条件在 0x41B84C
  检查 **字节 pm+0x24** 非 0（另有 ps+0xC&0x10000、pm_type、eFlags 0xC00、
  ps+0xC&0xC 条件与 0x4191B0 地面检查）。宿主 `OL_JUMP=1` 强制写
  pm+0x24=1 后 z 仍无变化 —— 说明还有前置（地面/flag）未满足或该字节
  在 PMoveSingle 内被覆盖；跳跃暂列未完成。
- **快照 pm_type**：编码器原用 cwd `pm_normal.flag`；新增
  `OL_SNAP_PMTYPE=<n>` 环境覆盖（runner 参数 `-SnapPmType`）。
  pm_type=1 时帧长 85B（turn+live，probe_pmtype_0.out）。
- `tools/run_probe.ps1` 增加 -Jump / -SnapPmType 参数；所有实验统一用它。

### 12.23 live 循环去重修复 + 比赛计数（2026-12-04）

- **重要 bug 修复**：ol_live_step 之前把**未加循环时间基**的 raw cmd 传给
  `ol_server_step_cmd`，其按 cmd.time 去重 → 第一包（32 条）之后所有重放
  包都被丢弃（开火/换弹只发生一次）。改为构造 `cc = *c; cc.time = t`
  （t = c->time + loop*512）再交给服务器。修复后 match 场景 14.3s 内
  shots=90（含自动换弹），移动/开火/击杀/重生全部持续工作。
- live 统计：`[live] step=… shots=… hits=… k=… resp=…`（g_live_shots/
  hits/kills/respawns）。
- 新增 match 流（forward=1 + buttons=1 + weapon=106）。
- 实测 `probe_match_0/1.out`：match 流下假人 3 发被击杀（k=1）并重生
  （resp=1），玩家跑到墙边 (1020,1442) 后持续开火换弹；30s 运行稳定。

### 12.24 跳跃调查结论（2026-12-04）

- PMF_JUMP_HELD 置位点 0x41B897；入口 0x41B820..0x41B871 的条件链：
  `ps->pm_flags & 0x110000` 为 0、**字节 pm+0x24 非 0**、
  **ps->pm_type(+4) == 0**、`ps+0x104 & 0xc00 == 0`、`ps+0xC & 0xC == 0`、
  且 0x4191B0 地面检查返回 0 → 进入置位分支（写 ps+0x56C/0x570/0x574）。
- 但 `OL_JUMP_PMTYPE0`（强制 pm_type=0 + pm+0x24=1）实测在 PMoveSingle
  内直接崩于 0x414332 —— pm_type=0 走的是另一条（非 WalkMove）路径，
  与能行走的 pm_type=5 不兼容。结论：本镜像里跳跃输入链与我们的合成
  playerState 组合不可用，跳跃暂标"未完成/需真实客户端 usercmd 样本
  或更完整的 ps 初始化"。
- 默认配置不受影响（OL_JUMP_* 仅实验开关）。

### 12.25 关键：镜像尺寸上限 + 双人 PvP 闭环（2026-12-04）

**镜像尺寸上限（重要约束）**：宿主变大会增长合并镜像的 SizeOfImage。
实测当 `sizeof > 0x0E66F000`（tail vsize > 0x98000）时，Com_Init 在
`0xBECB10` 阶段稳定 `Com_Error "88 %s" soundaliases/channels.def`
（longjmp 0xC4A7A1，exit 0）——不是随机 flake。把 sizeof 压回
`0x0E66D000` 后立即恢复。当前压缩手段：
- `g_world_vec` 0x2000 → 0x400；
- ol_run_pmove `ucbuf` 8192 → 4096；
- ol_live_start 的 `buf`/`buf2` 8192 → 4096。
以后加代码/静态数据必须重新看 merge 输出的 `tail vsize` ≤ 0x98000
（留余量更好），或把大缓冲改为堆分配。

**双人 PvP 闭环（OL_LIVE_2P + OL_PM_CMDFILE2）**：
- 第二玩家 client1 在 (600,1371,0) 有独立 ps/pm 与命令流；duel1 流
  （yaw=180°，按住开火）朝 −X 射击走过来的 client0。
- 实测 `probe_2p_fixed2.out`：client1 3 发命中（dist 230/221/204、
  loc=躯干）→ client0 hp 0、deaths=1；约 3s 后
  `[live] respawn client0 at (355 1371 0)`，随后 client0 再次走向
  client1 并被击杀 —— 移动/开火/命中/死亡/重生/再战全链成立。
- 注意：靶场出生点 z=0，假人/第二玩家起点也要用 z=0，否则眼高
  92 会从目标 72 高的 AABB 头顶掠过（第一次 2P 测试 hit=0 的真因）。

### 12.26 对局生命周期（时间限制 / 中场 / 下一回合 / 比分结束）（2026-12-04）

`ol_game_t` 新增字段并在 `ol_game_tick` / `ol_game_damage` 里实现规则：

| 字段 | 含义 |
|---|---|
| `time_limit_ms` | 0 = 不限时；state 1 中 elapsed 达到即进 intermission（state 2） |
| `intermission_ms` / `intermission_until_ms` | 中场停顿（默认 5000），到期后 round++、比分清零、全员重生、state 1 |
| `round` / `winner_team` | 当前回合号 / 结束方（-1 = 无） |
| `score_limit` | >0 时某队达到即 state 3（game over），winner_team 记录 |

`OL_GAME_TEST` 实测（全部 PASS）：

```
[gametest] join: alive=1 hp=100 at=(355 1371 0) state=1
[gametest] hit60: killed=0 hp=40
[gametest] hit60: killed=1 hp=0 respawn_at=4000
[gametest] tick3999: respawned=0
[gametest] tick4001: respawned=1 alive=1 hp=100 at=(872 996 -12)
[gametest] timelimit: state=2 n=0
[gametest] round2: state=1 round=2 n=1 alive=1
[gametest] scorelimit: state=3 winner=1 score1=1
[gametest] PASS
```

构建：merge 后 `tail section: rva=0xe5d7000 vsize=0x96000`（≤0x98000，安全余量
0x2000）。回归：SERVER/FIRE/COMBAT/WEAPON/EQUIP/SNAP/GAME 七组自测单独运行
全部 exit 0 / PASS。注意 `OL_USERCMD_TEST` 的 cases.txt 已不在仓库（旧生成物
丢失），需重建生成器才能跑该组；解码器代码未变。

### 12.27 跳跃闭环（宿主竖直物理）+ 引擎跳跃路径定论（2026-12-04）

**引擎侧静态结论（可复核）**

- `PM_CheckJump 0x40C810` 的 8 个门已全部逐条落到指令级：
  `ps+0xC & 0x40000 == 0`；`pm+4 - ps+0xD0 >= 500`；`ps+0xC & 0x400 == 0`；
  `ps+0xC & 4 == 0`；`ps+4(pm_type) < 8`；`StanceClass 0x414120 == 0`
  （读 `ps+0x16c` = viewHeightTarget：0 会被当成蹲，需 60）；`pm+8 & 0x400`；
  `pm+0x34 & 0x400 == 0`。命中后调 `0x40C180`（JumpVelocity）、
  `0x40C500(ps, pml, vel)` 写 `ps+0xD0/0x44/0x3C..`。
- 调用链只有两处：`0x415BF6`（在 0x415B70 内，要求 arg2 = pml_t 非空）与
  `0x41B3B3`（在 0x41B3A0 内）。PMoveSingle 0x41CB40 只在
  `ps+0xC & 8` 分支才走 `0x41B3A0`（0x41D8B4），否则走 `0x415B70/0x415840`。
- **实测**：直接以自建 pml 调 `0x40C810` 时，跳跃应用后的收尾
  `0x407E10`（0x40C8F4 调用）在合成状态上 AV（0x40779D，进程退出）。
  因此引擎原生跳跃链在本宿主 ps 上不可用（与 pm_type=0 的 0x414332 属两回事）。

**宿主竖直物理（OL_JUMPHOST）**

- 引擎 pm_type=5 的竖直模型只让 vz 衰减到 0、**从不为负也不落地**
  （实测 0→270 弧顶后 vz 渐近 0，z 单调上升）。
- 宿主接管 z：参考 `CODOL_SERVER_319/src/movement/movement.c` 常量
  （gravity 800、jump_velocity 270、eye 60），每步：
  1) 用 CM 向下 box sweep（`ol_ground_z`，AABB ±15/0..72，mask 0x02814011）
     取脚下地板 z；
  2) 距地 ≤0.5 视为站立：贴地、vz 归零；按住 jump(0x400) 则 vz=270；
  3) 空中：`vz -= 800*dt; z += vz*dt`（dt=0.016），落到地板则贴地归零；
  4) 回写 `ps+0x38/0x44` 后再 `ol_server_update_ps`（快照/状态用宿主值）。
- 实测 `probe_jh_2.out`：i=4 起跳 vz=257→…→0→负，z 0→55.8→下降，
  i=106 `[jumphost] land z=17.42`（该处地板抬高）；全程 20s 存活，
  `[live] step` 的 z 随地形 20–67 起伏，不再单调漂移。

**用法**：`run_probe.ps1 -Live -JumpHost -CmdFile build\walk.bin`
（内部置 OL_JUMP2：每 64 步按住 0x400 共 8 步，并保持 ps+0x16c=60）。
不带 OL_JUMPHOST 的普通 run 不受影响（z 仍恒 0，回归 `probe_reg_0.out`）。

**镜像尺寸**：本轮新增后 merge `tail vsize=0x97000`（上限 0x98000，仅剩 0x1000）。
后续加代码前必须先把大缓冲改堆分配或压缩，否则会触发 §12.25 的
Com_Init 0xBECB10 失败。

### 12.28 宿主玩法栈对抗式审计与修复（workflow wf_a8ca679c / 2026-12-04）

5 个维度评审 + 31 个 agent 对抗复核，17 条 confirmed（去重后 9 个根因），
全部修复并回归：

| # | 根因 | 修复 |
|---|---|---|
| 1 | **客户 1 重生被撤销**：respawn 只同步 client0 的 ps，随后 2P 块用旧 ps2 调 `ol_server_update_ps` 把死亡位置写回 game.players[1] | respawn 循环新增 `j==1` 分支：把 spawn origin/零速度写入 `g_live_ps2+0x30..0x44`；实测 `ps2 synced to (355 1371 0)` 后 p1 保持出生点 |
| 2 | **死亡玩家仍在跑装备/移动**：`ol_server_step_cmd` 只看 connected；live 循环对尸体继续 PMove/update_ps/开火 | `ol_server_step_cmd` 在视角/ADS 更新后 `if (!alive) return 0`；live 循环把开火+PMove+update_ps 整体包在 `if (players[0].alive)`，2P 块条件加 `players[1].alive`；实测死亡窗口 origin 冻结在 381,1371 |
| 3 | **重生不补弹**：装备状态机只在 join 初始化，打空弹后重生仍 0/0 | 新增 `ol_equip_refill`（clip=capacity、reserve=capacity*3、清 weapon_time/state，保留背包/槽位）+ `ol_server_respawn`，respawn 循环逐客户端调用 |
| 4 | **友军击杀给自己队加分**：`team_score[team & 3]++` 无受害方队伍校验 | `ol_game_damage` 按参考 `codol_mode_player_killed`：仅 `atk_team ∈ [0,4) && atk_team != vic_team` 才记 kills/比分/终局；`-1 & 3` 别名消失。`OL_GAME_TEST` 增友军场景（score/kills 不变） |
| 5 | **ADS 从未推进**：`aim_fraction` 恒 0 | `ol_client_t` 增 `aiming/aim_fraction`，step_cmd 按参考 4/s 斜坡 clamp[0,1]；快照 idx20/41 用真实值。`OL_SERVER_TEST` 增 ADS 断言 |
| 6 | **reliable 背包文本被解码但不用** | `ol_live_start` join 后回放 `reliable[]` 到 `ol_equip_select_backpack`（两个客户端各自）；实测 reliable.bin → 快照 free=36/108（custom2 1157） |
| 7 | **墙面遮挡与射线方向差一条命令**：`ol_wall_distance` 读 ps+0x160，而 ps 角度原本在开火后才写 | 把 ps/ps2 的 float 角度写入移到 `ol_server_step_cmd`/`ol_wall_distance` 之前（两个分支） |
| 8 | **跳跃状态下重生**：`s_z/s_vz` 函数静态不随重生重置 | 提升为文件级 `g_live_jz/g_live_jvz/g_live_jinit`，respawn j==0 分支重同步到出生 z、vz=0 |
| 9 | **实体段 eType 表错误**：raw 实体按 eType0 的 {2,3,4}/45 写，但 live 标 eType1（表 {2,1,6}, client 47, ground 30） | 新生成器 `tools/gen_entity_field_map.py` → `src/ol_entity_field_map.inc`（24×5，来自 fixtures/entity_field_tables_20261025.json）；`bw_write_entity_fields` 按 e->type 选表、升序写，`lastChanged` 用该表最大 index。`OL_SNAP_TEST` 增 eType1 实体段用例（+17B vs 无实体，y 变化会改变字节） |

**证据**（`build/`）：
- `probe_2p_respawn_0.out`：client0 三发被击杀 → 死亡窗口 origin 冻结 →
  `[live] respawn client0 at (355 1371 0)` → 下一 step (557,1371) hp=100。
- `probe_2p_p1respawn_0.out`：client0 击杀 client1 → `respawn client1` →
  `ps2 synced to (355 1371 0)` → p1 保持出生点并被再次击杀（k=2）。
- `probe_reliable_0.out`：`free=36/108`（custom2 槽位生效）。
- `probe_all_0.out`：JumpHost + 2P + 重生同跑 15s 无 fault。
- 自测：SERVER/GAME/SNAP/FIRE/COMBAT/WEAPON/EQUIP 全 PASS（新增断言含上方 4/5/9）。

**镜像尺寸**：本轮仍 0x95000（≤0x98000）。此前把 `host_hdrs[200]→[112]`
（11 固定类型 + ≤93 技术集名 = 104 上限）腾出 0x2000，勿再随意放大静态数组。

### 12.29 对局生命周期接入常驻 live 循环（2026-12-04）

此前时间限制/中场/下一回合/比分结束只在 `OL_GAME_TEST` 里验证；本轮接进
`ol_live_start/ol_live_step`：

- 新环境变量（`run_probe.ps1 -LiveTimeLimit <ms>` / `-LiveScoreLimit <n>`）：
  `OL_LIVE_TIMELIMIT`、`OL_LIVE_SCORELIMIT`，在 join 后写入 `g_live.game`。
- 冻结规则：开火 / PMove / `ol_server_update_ps` / 2P 块现在都要求
  `game.state == 1`（死亡等待与 intermission/game over 一律冻结）。
- **回合切换重同步**：`ol_game_tick` 的中场结束分支会为所有在线玩家重新
  出生，但这些人"一直是 alive"，was_alive 边沿检测看不到。`ol_live_step`
  改为比较 `game.round`：变化时对每个在线客户端调用 `ol_server_respawn`
  并把 origin/零速度写回对应 engine ps（含 `g_live_jz/jvz/jinit` 重置）。
- `[live] step` 摘要新增 `state/round/score=a/b`；2P 下每 64 步打印
  `[live] p1 origin=...`。

**实测**

- `probe_score_0.out`（fire vs idle，`-LiveScoreLimit 1`）：
  `[game] score limit reached: team 0 wins` → 之后
  `state=3 round=1 score=1/0`，shots 冻结在 3。
- `probe_round_0.out`（walk0 vs idle，`-LiveTimeLimit 3000`）：
  `[game] round 1 time limit reached` → state=2、origin 冻结在 (913,1371)；
  5s 中场后 `[game] round 2 started` + `[live] round 2 started: resync` →
  state=1 round=2 score=0/0，client0 从出生点重新行走、p1 在出生点。
- `probe_spawns_0.out`：靶场真实 entity lump 的 2 个 info_player **同点**
  `(355 1371 0)`（yaw 90/30），所以回合开始时 2P 会重叠出生 —— 是地图数据
  如此，不是重生 bug。若要多点出生，需要从别的 spawn 类名或 dm 出生列表取。

### 12.30 跳跃键位来自真实 usercmd 位流 + 出生点全量日志（2026-12-04）

- `tools/gen_usercmd_stream.py` 新增 `jump` 模式：32 条命令中前 8 条
  `buttons=0x400`（其余 0，yaw/forward 0），用冻结参考编码器产出 `build\jump.bin`。
- `run_probe.ps1 -JumpWire`：只置 `OL_JUMPHOST`，**不**像 `-JumpHost` 那样
  由宿主强制按键 —— 跳跃输入完全来自解码后的 usercmd。
- 实测 `probe_jumpwire_0.out`：`[jumphost] launch` 出现在 i=1..4、
  i=65、129、193…（每次按键窗口起点，空中共 60+ 步不等），证明
  **0x400 按钮位经 base64 位流解码 → pm+8 → 宿主竖直物理**这条链成立。
- `[spawns]` 解析日志现在列出前 8 个出生点（`probe_spawns_0.out` 确认靶场
  两个 info_player 同为 `(355 1371 0)`，yaw 90/30）。

### 12.31 阶段 A 完成：一键回归 / 用例集恢复 / 镜像空间（2026-12-04）

**A1 一键回归** `tools\run_regression.ps1`：7 组宿主自测 + usercmd 600 用例 +
5 个 live 场景（basic/2p_respawn/jump/round/score）。实测 **13/13 PASS，
退出码 0**，日志在 `build\regress\`（`SUMMARY.txt`）。缺 usercmd 流时脚本会
自动用 `gen_usercmd_stream.py` 生成 `walk/turn/fire/idle/jump.bin`。

**A3 usercmd 用例集恢复**：
- 冻结参考包里的 `tools/cases.txt`（361,942 B，600 行，格式 key bodyhex expected）
  已复制回本项目 `tools\cases.txt`；实测 `[ucselftest] PASS (mismatches=0)`。
- 新增 `tools\gen_user_cases.py`：定位参考包（默认路径，可用 `CODOL_REF_DIR`
  覆盖）并运行其 `gen_cases.py`（seed 0x51ED，写出前自校验）重生成。
- 回归脚本把 cases.txt 复制到 `%TEMP%\codol_cases.txt` 再传给 EXE：CRT 的
  `fopen` 走 ANSI，项目路径含中文时打不开（实测）。

**A2 镜像空间**：`host_hdrs[112][0x68]`（11.6 KB BSS）改为启动时
`VirtualAlloc` 堆数组（宏 `OL_HOST_HDR(n)`）。实测 merge
`tail vsize 0x95000 -> 0x92000`，host SizeOfImage 0x6e000 -> 0x69000；
离 0x98000 上限余 **0x6000**。改后全量回归 13/13 PASS（含 boot 路径）。

### 12.32 阶段 B：快照/对局工程/多客户端（2026-12-04）

**B1 快照补全与逐字节黄金对照**
- 2P/多人实体段：`ol_live_step` 现为**每个在线客户端**写一条实体（编号=client+1、
  升序、clientNum 在 raw+0x94）；`OL_SNAP_ENTS=1` 时 2P 帧 114B、4 人帧 129B。
- **黄金对照**：把冻结参考实现 `CODOL_SERVER_319_20261021/src/battle/snapshot.c`
  原样复制到 `tools/refsnap/`，用同一份 `codol_snapshot.h` 编出
  `build/refsnap/Release/refsnap.exe`（`tools/refsnap/CMakeLists.txt`）。
  `tools/gen_snapshot_golden.py` 在干净目录跑它，产出
  `src/ol_snapshot_ref_golden.inc`（首帧 84B / 后续帧 84B / eType0 实体帧 101B）。
  `ol_snapshot_selftest` 通过新钩子 `codol_snapshot_set_no_overrides(1)`
  （禁用所有 cwd 覆盖文件与 OL_SNAP_PMTYPE）构建同输入，**逐字节 memcmp 全等**：
  `[snaptest] ref golden first=84/84 later=84/84 ent0=101/101`。
- 备注：参考 `snapshot.c` 本身不编码 eventSequence/events/回合/比分，宿主未擅自添加。

**B3 对局工程**
- `ol_game_t` 增 `restart_ms / game_over_at_ms`：终局后经过 restart_ms
  （0=保持终局）自动开新局（round=1、比分清零、全员重生、state=1）。
- live 环境 `OL_LIVE_RESTART`（`run_probe -LiveRestart`）；回合检测同时识别
  `3 -> 1` 转换（round 回到 1 不再递增），触发 ps/ps2 重同步。
- `OL_GAME_TEST` 增：restart（state3→1/round1/score0/alive）与
  终局后 join 不改变 state、leave 后伤害 no-op。`live_restart` 场景 PASS。

**B2 多客户端（2..8，实测 4）**
- `OL_LIVE_CLIENTS`（`run_probe -Clients N`）：额外客户端 2..N-1 的
  cmd 列表 / playerState / pmove_t 全部 **VirtualAlloc 堆分配**
  （`OL_XPS(e)` 步长 0x4000，`OL_XPM(e)` 0x130），各自可指定
  `OL_PM_CMDFILE<N>`（缺省复用主命令流），轮换队伍 `ci & 1`。
- 每步流水线与 client0 相同（角度→去重/装备→开火→PMove→回写）；
  重生/回合重同步覆盖所有客户端；快照实体段覆盖所有在线客户端。
- **关键引擎事实**：`PMoveSingle` 入口 `0x407EA0` 会读
  `ps+0x3918`、`ps+0x3888`（武器/动画记账）。静态 ps 只有 0x420，
  此前靠相邻 .bss 内存"侥幸可读"；堆 ps 必须至少映射到 +0x3920，
  否则 4 客户端首帧即 AV（实测 0x407FA7，edi=ps）。现每份额外 ps 保留
  0x4000 零尾。
- 实测：`probe_cli4_1.out`（4 人 12s 稳定、快照 129B）；
  `probe_cli4_combat.out`（4 人开火互杀、client2/3 重生、比分 2/1、0 fault）。
- 回归新增 `live_clients4`，全套 **16/16 PASS**。

**镜像尺寸**：多客户端代码/静态实体数组使 merge tail 回到 **0x95000**
（上限 0x98000，余 0x3000）。若再加功能，优先把 `raw[8][280]` 等改堆。

**B4 未做（需先静态确认）**：站/蹲/卧。`StanceClass 0x414120` 只读
`ps+0x16c`（22=prone / trunc(scale*40)=crouch / 60=stand）与 `ps+0xac`；
但"蹲/卧"按钮位、速度系数与 PM_Duck 路径尚未从本 build 静态确认，
贸然实现会引入猜测常量。建议下一步先做 PM_Duck/按钮位的静态分析。

### 12.33 B4：宿主姿态（蹲/卧）+ 引擎姿态静态定论（2026-12-04）

**静态定论（workflow wf_8211b9ff，9 条 confirmed）**
- `PM_CheckDuck = 0x417D10..0x418925`（__thiscall，ecx=pmove_t，1 个栈参 pml），
  范围内所有 `ps+0x16c` 写入都在它里面；没有独立的 PM_Prone 设 target。
- 高度常量：站 `trunc(scale*60)`、蹲 `trunc(scale*40)`、卧 `trunc(scale*11)`
  （helper 0x410570/0x4105A0/0x4105D0，常量 0xDE8068=60.0、0xDE8218=40.0、
  0xDE8210=11.0）；`ps+0x16c=0x16(22)` 是 LASTSTAND（pm_type=7），不是卧。
- `ps+0xac` = **视角高度缩放**（float，默认 1.0），引擎内无写入者（仅 spawn
  拷贝 ps 块），宿主必须自行置 1.0 —— 之前 memset 0 会让 target=0 被判成蹲。
- **速度倍率函数 0x414F40**：站 1.0、stance1 0.15、蹲 0.65、卧 0.2；在
  0x4151E9（speed getter，PM_WalkMove 0x415690 调用）与 0x418FBB 应用。
- 引擎原生姿态在我们的合成 ps 上不可用：`pm_type==5` 分支
  （0x417D32/0x417D7A）每帧清 pm_flags bit0/1 并把 `ps+0x16c` 写 0；
  实测 OL_FORCE_STANCE 设 40/11 后 PMove 后仍读回 tgt=0、速度 190。

**宿主实现（B4）**
- `ol_client_t` 增 `stance(0/2/3)`、`prev_buttons`、`stance_time`、`has_stance_time`。
- 按钮（**暂定**，引擎未确认）：`0x200` 蹲切换、`0x100` 卧切换，250ms 防抖
  （重放同一 usercmd 包时不会抖动）；`OL_SERVER_TEST` 增三条断言。
- 速度：`ol_live_maxspeed()` 用已确认倍率缩放 `ps+0xB0`
  （蹲 190*0.65=123，卧 190*0.2=38）。
- 高度：PMove 后按姿态回写 `ps+0x16c/0x170`（站 60/蹲 40/卧 11）；快照的
  idx34 仍是常量 60（待后续把姿态高度接进快照）。
- 生成器新增 `crouch/prone` 流；回归新增 `live_crouch`（`stance -> 2` +
  `tgt=40`）、`live_prone`（`stance -> 3` + `tgt=11`）。实测 crouch
  `vxy=123`、prone `vxy≈46–50`（减速中）。
- 全量回归 **18/18 PASS**；merge `tail vsize=0x96000`（上限 0x98000，
  只剩 0x2000，后续功能务必先改堆分配）。

### 12.34 C1：第二张地图支持（mp_killhouse_sh 已跑通）（2026-12-04）

**地图名参数化**
- `g_sv_map` 仍由 `OL_SV_ZONE_NAME`（`run_probe -MapName`）覆盖；新增
  `ol_map_names_init()` 生成 `g_map_zone[3]`（`<map>`/`<map>_load`/`<map>_const`）、
  `g_map_dbsp`（maps/mp/<map>.d3dbsp）、`g_map_gsc`（_fx.gsc）并写入
  `g_cm_name`（CM_LoadMap 包装器）。
- zone 队列 / 0x49F180 轮询 / zone 槽打印 / col_map 四个候选名 / gsc 路径
  全部改为使用上述缓冲；`mp_firingrange` 只作为默认值保留。
- `main.c`（--probe）在引擎启动前预留 0x2D000000..0x2D800000 作为
  "baked scratch"（dump 期该范围是镜像；见下）。

**实测**
- `-MapName mp_killhouse_sh`：zone ready 450ms、`col_map = 0x02810380`、
  `SV_Map returned`、CM 1627 brushes / 2061 nodes、1 个出生点
  `(3596 -230 48)`；`-Live` 12s：从出生点沿 +Y 行走、z 随地形 48→52→60，
  无 fault（`probe_map_kill_live.out`）。回归新增 `live_killhouse`。
- `mp_cargoship`：zone/col_map 都能解析，但 SV_Map 内一个 baked scratch 写
  落在 0x2D290000（dump 期是 5.2MB 镜像）。预留该区后 memset 成功，
  但后续执行流跳到栈地址（0x0019C694, DEP）——说明该图依赖
  0x2D290000 处那个**模块**（firingrange/killhouse 不需要）。
  已把 VEH 的 "image page protect" 限制为**非可执行页**，避免改坏代码页后
  执行垃圾（此前导致 0x920133B2）。cargoship 暂标"依赖缺失模块"。
- 回归 **19/19 PASS**；merge `tail vsize=0x96000`（上限 0x98000，余 0x2000）。


### 12.35 C2：装备槽武器表修正（2026-12-04）

`ol_weapondef_for_base` 之前把 custom2 的两个槽位都近似成 vector：
- `1158`（15 发、90ms 半自动）实际是 **M9 手枪**：fixture 中
  `m9gold_mp`（clip 15 / fire 90 / reload 1799/2000/1350 / damage
  50-45-45-33-24-19、range 275/700/900/1200、头/颈 ×1.4）。
- `317`（capacity 0、fire 800）实际是 **近战刀**：`defaultknife_mp`
  （clip 0 / fire 800 / damage 全 0）。
两条已按 fixture 数值写入 `g_host_extra` 并映射；`OL_WEAPON_TEST` 增断言
（M9 300 距离 45、爆头 63；刀 0 发 800ms）。全量回归 **19/19 PASS**。

**空间**：为抵消新表增长，把依赖追踪数组 `g_seen_*[512]`（6 KB）改为
`VirtualAlloc` 堆分配（`ol_diag_init` 惰性初始化），
merge `tail vsize 0x97000 -> 0x95000`（余 0x3000）。

**未做**：没有新增背包/武器解锁路径——装备状态机只认参考实现里的
custom1/custom2 两个背包；继续扩容需要客户端/参考里的 loadout 定义，
而不是再往表里塞武器。



### 12.36 C3：实体段离线往返校验 + 回归重试（2026-12-04）

**实体段独立解码器（src/ol_snapshot.c）**
- 按客户端读取器 0x671170 的语义实现独立读位器 `sbr_*`：
  LSB-first 位流、`bytes_` 追加在流尾（与编码器 `bw_*` 的 len/bit 双指针语义镜像）、
  实体号 1 位/11 位、skip 字段 1 位或 3 位游程、origin 7 位 delta 或 16 位居中异或。
- `OL_SNAP_TEST` 新增用例：把一个 eType=1 raw 实体（x=100,y=200,z=30,
  clientNum=1, ground=2046）用 `bw_write_entities` 编码后解码，断言：
  - 实体号 1、removed/changed/new 位、lastChanged=47（eType1 表最大 index）；
  - 字段序列 **0(eType),1(y),2(x),6(z),30(ground),47(clientNum)** 与
    `CODOL_ENTITY_FIELD[1]` 一致，origin 解码回 200/100/30；
  - 终止实体号 2047。
  实测 `[snaptest] entity round-trip ok (17 bytes)`。

**回归稳定性**
- 连续跑多个 probe 时偶发一次 Com_Init 阶段 boot 失败
  （`0xC4A7A1`，非确定；隔离重跑必过）。`run_regression.ps1` 的
  Run-Live 现在失败会**自动重试一次**（间隔 800ms），详情标 `(retried)`。
- 全量回归连续两次 **19/19 PASS**（含重试逻辑）；tail vsize 0x95000。

**仍开放**
- cargoship 依赖 0x2D290000 处 dump 期模块（见 12.34）。
- 快照 idx34 ViewHeight 仍是常量 60，未接宿主姿态高度。

### 12.37 外部项目 r1xo 审计 + IIPS .ifs → .ff 提取（2026-12-04）

**r1xo-server 审计结论（只读，workflow wf_6de22a2f）**
- `f:\下载\r1xo-server` = 4 文件外壳 + `server\`（codoMP_319.exe 8,444,632 B、
  config、data 1.73 GB：21 个 .ff、8 个 .iwd、16,095 个模型、1,441 个 .gsc）。
- 版本自述 `r1-server-319 9dde7f4 plus uncommitted changes`；**AGPL-3.0，
  无源码**（无任何 .c/.h/.git）。⇒ **不得链接/嵌入/移植**，只能作为黑箱
  oracle（后续网络解冻时）。
- 端口 28962/28966/28970（`net_port` cvar，无字面量）；默认 Master
  127.0.0.1:20810；完整 CoD 系 OOB 命令集与 bdDTLS 尺寸（29/16/38/219/114）。
- 启动契约：`-GameDir` 需含 `IIPS\IIPSDownload`；`-GameDir` 首次写
  `data\local.json`；c1_keys 回退（零售 exe 7.84 MB < 9 MB）→
  `data\base\c1_keys.bin`。
- 关键机制：`+set codol_319IipsPath` / `codol_319CachePath` / `codol_319ZonePath`，
  LoadLibrary `IIPS\IFS2.dll`（校验 "3.19.26.22"），枚举 ff_*.ifs，
  读 IFS listfile 建 `_ifs_index.tsv`，按需解出 `<zone>.ff` 到 cache。
- **这些 dvar 在零售引擎镜像里 0 命中**（engine_319_clean.bin），所以
  codol_dedi 不能靠它们启用 IIPS；走宿主自己实现。

**★ 直接可用的成果：IIPS .ifs 内嵌的就是 .ff**
- `tools/extract_ifs_ff.py`：`nifs` 容器 → 第一个 `IWff0100` → 下一个
  `IWff0100` 之间的字节即 fastfile。只读 IIPS，写到 `build\iips_cache\`。
- 验证：`ff_init_mp_firingrange_V35.ifs` / `ff_init_mp_killhouse_sh_V69.ifs`
  解出的 .ff 与 `COD OL\main\*.ff` **逐字节相同（MATCH）**。
- 零售安装有 **974 个 .ifs（22.14 GiB）**，可推导约 87 个地图 token
  （81 MP / 4 ZM / 2 ZA）。

**新地图实测（临时把解出的 .ff 放入 COD OL\main 后跑 --probe，测完删除）**

| 地图 | 结果 | 备注 |
|---|---|---|
| mp_nuked | ✅ SV_Map OK | 出生点 (176 -488 -28)，brush 1756 |
| mp_dome | ✅ SV_Map OK + live 移动 | 出生点 (992 -463 -374)，brush 2129 |
| mp_offshore | ✅ SV_Map OK | brush 6531，spawn 解析 0 |
| mp_mountain | ✅ SV_Map OK | brush 3599，spawn 解析 0 |
| mp_mogadishu_sh | ✅ SV_Map OK | brush 4900，spawn 解析 0 |
| mp_highrise | ❌ | execute fault（栈地址 DEP） |
| mp_afghan | ❌ | zone/col_map/spawn 均 OK，随后 `0xB2013AC7` 执行崩 |
| mp_crash_tropical | ❌ | `0xA10138F0` |
| mp_cross_fire | ❌ | `0x290139CF` |
| mp_overgrown | ❌ | `0x620139D9` |

⇒ IIPS 提取能**不依赖 r1xo 代码**把地图数从 2 扩到至少 7；失败图与
cargoship 同类（依赖 dump 期模块/烘焙指针，execute 违例）。

**注意**
- 当前加载新图需要把 .ff 临时放进 `COD OL\main`（测后已删除）。这是对
  游戏目录的**临时写入**；下一步应做宿主侧 zone open 重定向（0x484C10
  的路径基址来自 `[0x33e9998]+0xC`，可临时改指 cache 目录），避免写游戏目录。
- 部分新图 `[spawns]` 解析为 0：出生实体类名不同（需补 classname）。
- `build\iips_cache\` 现有 12 个 .ff ≈ 373 MB（可随时删除重建）。

### 12.38 IIPS 缓存重定向（不再写 COD OL\main）（2026-12-04）

**实现**
- zone 路径前缀改为 **启动期 shim**（`ol_boot.c: ol_engine_flatten_zone_prefix`），
  挂在 `0x77B3B0`：
  - `main\<name>.ff` 存在 → 返回 `""`（引擎默认 `main\`，原行为）；
  - 否则若 `main\zcache\<name>.ff` 存在且 `OL_IIPS_CACHE=1` → 返回 `"zcache\"`；
  - 否则 `""`。
- `tools/setup_iips_cache.ps1 -Map <map>`：从 IIPS 提取 `<map>.ff` 到
  `build\iips_cache\`，并建 **junction** `COD OL\main\zcache -> build\iips_cache`；
  `-Remove` 只删 junction（不删目标）。`-List` 看缓存。
- `run_probe.ps1 -IipsCache` → `OL_IIPS_CACHE=1`。
- 注意：引擎最终路径是 `main\<prefix><name>.ff`，所以 junction 必须在
  `main\zcache`（不是游戏根目录）。

**实测（全部未向 main 复制任何 .ff）**
| 地图 | 结果 |
|---|---|
| mp_nuked | ✅ SV_Map OK + live 移动（出生 176 -488 -28，brush 1756） |
| mp_dome | ✅ OK（2129） |
| mp_offshore | ✅ OK（6531） |
| mp_mountain | ✅ OK（3599） |
| mp_mogadishu_sh | ✅ OK（4900） |
| mp_highrise | ❌ 栈地址 DEP（与模块依赖同类） |
| mp_afghan | ❌ 执行期 AV（此前 0xB2013AC7） |

测试后已 `-Remove` junction；`COD OL\main` 无任何新增 .ff。默认 19 项回归
（firingrange/killhouse）在 shim 改造后仍 **19/19 PASS**。

### 12.39 R1/R2/R4：出生类名普查、地图矩阵、快照 ViewHeight（2026-12-04）

**R1 出生点解析（重要行为变化）**
- `ol_entity_lump_spawns` 重写为**逐实体块**解析（origin 可在 classname 之前），
  并接受 `info_player*` **与** `mp_*spawn*`（`mp_dm_spawn`、`mp_tdm_spawn`、
  `mp_dom_spawn_*_start`、`mp_sd_spawn_*` 等）。
- 新增 `OL_SPAWN_CENSUS=1`（`run_probe -SpawnCensus`）打印 lump 中
  player/spawn 相关 classname 计数。
- 普查结果：dome/offshore/mountain/mogadishu 的出生类都是 `mp_*spawn*`
  （以前解析为 0）；**firingrange/killhouse 也从 2/1 个变为 64 个**（取 lump
  顺序前 64）。实测 offshore live：出生 (-2076 228 24)、正常行走。
- 回归 `live_2p_respawn` 的坐标断言改为任意坐标（重生点现在取决于
  spawn_cursor，可能是 (872 996 -12) 等）。

**R2 地图矩阵脚本**
- `tools/test_iips_maps.ps1`：提取（缺则）→ 建 junction → 逐图 `--probe`
  → 分类 OK/PARTIAL/FAIL + brush/spawn/fault → `build\regress\iips_matrix.txt`，
  默认结束后删除 junction（`-KeepJunction` 保留，`-All` 枚举所有 ff_*.ifs）。
- 实测默认 10 图：**OK=5**（nuked/dome/offshore/mountain/mogadishu），
  FAIL=5（highrise/afghan/crash_tropical/cross_fire/overgrown，均为执行期 AV）。

**R4 快照 ViewHeight 接姿态**
- `codol_snap_equip_t` 增 `view_height`（默认 60）；build 的 idx34/idx38 使用它；
  live 每帧按 stance 传 60/40/11。
- 黄金向量不受影响（默认 60，84/84/101 仍逐字节相等）；新增自测：
  view_height=40 与 60 的帧必须不同。全量回归 **19/19 PASS**。

### 12.40 R5/R6：IIPS 缓存产品化 + 可选回归场景（2026-12-04）

**R5 缓存一条龙**
- `run_probe.ps1 -IipsCache -MapName <map>`：先调 `setup_iips_cache.ps1 -Map`
  （按需提取 .ff + 建 junction），再设 `OL_IIPS_CACHE=1` 启动；
  无 `-MapName` 时明确提示并要求补参数（不再静默退回默认图）。
- `tools/test_iips_maps.ps1` 仍是批量判定的唯一入口（提取→junction→逐图
  分类→`build\regress\iips_matrix.txt`→默认删 junction）。

**R6 可选 IIPS 回归场景**
- `run_regression.ps1 -Iips` 在默认 19 项之外追加 2 个场景：
  `live_iips_nuked`、`live_iips_dome`（各 10s，`walk.bin`）。
- 断言改为“地图身份 + live 推进”而非具体出生坐标：
  `map identity overridden: '<map>'[\s\S]*\[live\] step=64`。
  原因：R1 改了出生点顺序（nuked 首点从 `(176 -488 -28)` 变为
  `(-1602 1176 -24)`），坐标断言会随地图数据/解析顺序漂移。
- `live_killhouse` 同步改用同一断言（原来钉 `(3596 -230 48)`）。
- 回归结束自动 `setup_iips_cache.ps1 -Remove`，只删 junction。

**实测（2026-12-04）**
- `run_regression.ps1 -Iips` → **total=21 failed=0**，`iips: junction removed`；
  运行后 `Test-Path 'COD OL\main\zcache'` = False，无残留 `codol_dedi` 进程。
- 默认 `run_regression.ps1` 仍 19/19 PASS。

### 12.41 R3：大地图执行期崩溃根因（实体上限 + Com_Error 死 longjmp）（2026-12-05）

**现象**：mp_highrise / mp_afghan / mp_crash_tropical / mp_cross_fire /
mp_overgrown 在 SV_Map 期间以执行期 AV 退出（目标地址每次不同：
0x8E013920、0x75013367、0x670107B0、栈地址 0x0019C694 …）。

**定位过程（全部实测）**
1. 在 `__report_gsfailure`（0xC48370）入口挂钩，拿到失败帧的返回地址
   `0x4F8B6D`（Com_Init_Try_Block 尾部函数 0x4F8B20 的 GS cookie 检查）。
2. 入口侧挂钩（0x4F8B33）证明：进入时 cookie 正确
   （stored == global ^ ebp），退出时 `[ebp-4]` 已被清零、`[ebp+4]` 也被清零
   —— 该帧在 0x4F8B20 仍处于动态范围时被复用/覆盖。
3. 0x4F82E0 = **Com_Error**：打印后经 CRT 的 TLS jmp_buf
   （`fs:[0x2c] -> slot0 -> +0x10 -> +8`）调用 `longjmp`（0xC40680）。
   0x4F8B20 在启动期用 `_setjmp3`（0xC435C0）在该槽装了 jmp_buf。
4. 宿主从 WinMain 帧循环（更浅的栈）驱动 SV_Map；启动期的 Com_Init_Try_Block
   帧已作废。SV_Map 中一旦 Com_Error，longjmp 落回 **已作废的 0x4F8B4C 帧**
   → 在回收过的栈上继续执行 → 野跳转（每次目标不同）。
5. Com_Error 的消息经 0x33E7958 缓冲区拿到：先是 **423**（实体上限），
   过滤后是 **341 %s "model"**（实体串 token 化错误）。

**修复（两处，均在宿主侧）**
- `ol_sv_map_main` 现在是包装器：调用前把自建 jmp_buf（用引擎自己的
  `_setjmp3` 0xC435C0 初始化）写入 CRT TLS 槽，SV_Map 期间任何 Com_Error
  都 longjmp 回宿主；宿主记录 0x33E7958 的消息并放弃本次加载（不再崩溃），
  结束后恢复原 jmp_buf 指针。→ `[comerror] SV_Map aborted by Com_Error: ...`
- **实体上限**：G_Spawn（0x4ED190）在实体数 == 0x7FE(2046) 时
  `Com_Error(2,"423")`。mp_highrise 实体串有 **2856** 块，其中
  `node_pathnode` 1410、`node_negotiation_*`/`node_cover_*` 421。
  客户端由 GSC 的 spawn 函数把 node_* 转成路径点并释放 gentity；本宿主
  不跑 GSC，于是全部滞留。新函数 `ol_filter_node_entities`：实体数 > 1900
  时复制一份去掉所有 `classname "node_*"` 的实体串（块间补 `\n`，
  Com_Parse 需要空白分隔），并把 level+4 指向副本。
  highrise：2856 → 1025（1831 个 node_* 丢弃）。

**实测**
- `tools/test_iips_maps.ps1` 默认 10 图：**OK=10 / FAIL=0**
  （highrise 3365 brushes、afghan 2295、crash_tropical 2568、
  cross_fire 2334、overgrown 4058）。
- highrise live：`[live] online ... client0 at (-1584 6000 3248)`、
  `[live] step=64 ... state=1`（走位到 y=6181）。
- 全量回归 `-Iips`：新增 `live_iips_highrise` 场景，**22/22 PASS**。

**注意**
- 过滤只丢弃 `node_*` 实体（AI 寻路/掩体节点）；本服不跑 AI，安全。
  若将来接 AI，需要实现 node_* 的 spawn 函数（转路径点并释放实体）。
- 阈值 1900 留出余量（引擎上限 2046）。

### 12.42 空间治理 + 全量地图枚举（2026-12-05）

**空间治理（P0）**
- 宿主镜像原本顶在 `SizeOfImage=0x6F000`（tail 0x98000 上限）。
  给宿主加 `/Os /Gy`（CMakeLists）后：`.text` 0x46D8E → **0x3D42E**，
  `SizeOfImage` 0x6F000 → **0x66000**，合并后 **tail vsize 0x98000 → 0x8F000**
  —— 重新获得 **0x9000（36 KB）** 余量。全量回归 22/22 通过。
- 同时修掉一个被 /Os 暴露的**宿主诊断缓冲区溢出**：
  `[firstfault]` 处理器的 `char l[200]` 实际要写 ~220+ 字节，
  /O2 时溢出落在无害栈槽，/Os 时踩坏关键帧导致 `rep movsd` 野写崩溃
  （表现为 zone finalize 后静默退出）。已扩到 512；`raise_hook` 的
  `line[400]` 同样扩到 2048（`[cxxcatch]` 最多 8 条 × ~200 字节）。

**全量地图枚举（P1，87 个 token）**
- `tools/test_iips_maps.ps1 -All`（已加失败重试一次）：
  **单遍 78 OK / 9 FAIL**；其中 mp_bootleg_sh、mp_nuked 是 Com_Init 偶发
  （0xC4A7A1），复测 OK → **80/87 可载**。
- 剩余 7 张 FAIL：mp_battlecity、mp_battlecity_mountains、mp_deathmarch_chap1_c、
  mp_hunted_spring、mp_nightshift_sh、mp_suburbs、mp_tunisia。
  定位到崩溃在引擎 zone 解码的 `rep movsd`（0xC42847，调用点 0xBE898E）：
  目标缓冲区（引擎堆，~0x60000）末尾越界写入相邻的已保留页
  （`[backing] FAIL ... st=0x1000 rg=0x3000`）。这是 DLC/addon 地图的
  zone 数据/尺寸不匹配，属于引擎侧数据问题；尝试过预提交 0x26000000 区间
  只会让堆地址漂移（0x27B7→0x29B7），不收敛，已回退。后续需要 zone 解码
  的尺寸来源（0xBE898E 的 EBP/ESI 计算）或 addon zone 依赖分析。
- `mp_bridge`、`mp_con_spring` 可载但 `spawns=0`：它们是战役/合作地图
  （实体类为 script_origin 等，没有 mp_*spawn），不是解析 bug。
- 新增 `tools/run_server.ps1`：选图 → 按需准备 IIPS 缓存 → 无头常驻运行。

### 12.43 7 张 DLC 图的 zone 解码越界：进一步定位（2026-12-05）

- 失败集：mp_battlecity、mp_battlecity_mountains、mp_deathmarch_chap1_c、
  mp_hunted_spring、mp_nightshift_sh、mp_suburbs、mp_tunisia（87 token 中
  其余 80 张可载）。
- 崩溃点：引擎 `rep movsd`（0xC42847，同函数内还有 0xC4CFCC 等内部入口），
  写目标 0x27B1xxxx 的 zone-hunk 缓冲，越过缓冲区末尾写进相邻的
  **0x27B70000 处 0x3000 保留页**（`[backing] FAIL ... st=0x1000`）。
  backing 处理器能逐页提交 0x27B10000..0x27B60000，但 64 KB 粒度区域
  被部分保留后无法再提交剩余页。
- 已排除：
  - 不是 0xBE89xx 的图像解码拷贝（`OL_ZCOPY` 探针只看到 4/0x100/0x800
    字节的小拷贝，目标不在崩溃区间）；
  - 不是 com_memory arena 耗尽（`OL_ARENA_EARLY=1` 提前扩到 64 MB 后
    地址/崩溃不变）；
  - 预提交 0x26000000 区间只会让堆地址漂移（0x27B7→0x29B7），不收敛。
- 新增诊断（env 门控，默认不影响运行）：
  - `OL_ZCOPY=1`：把 0xBE898E/0xBE89AA 两个图像解码 memcpy 调用点
    重定向到 `[zcopy]` 日志；
  - 同开关下把引擎 memcpy 入口 0xC427F0 换成 `[emc]` 记录器
    （打印调用点 RA、dest/src/size，过滤目标在 0x27A00000-0x27C00000
    或 size≥0x1000 的拷贝）。
- 下一步方向：从 zone loader 的 hunk 分配尺寸（rawstack 可见
  0x49680C / 0x497BDE / 0x4981AE、0xBF5420 调用）与 .ff 块头尺寸
  对比，确认是“分配小于块尺寸”还是“块尺寸字段被新版 DLC 数据改写”。

### 12.44 打包入口：dedicated.cfg + run_server.ps1（2026-12-05）

- `dedicated.cfg`（工程根目录，键值 + `#` 注释）：
  `map` / `iips_cache` / `live` / `cmd_file` / `log`。
- `tools\run_server.ps1` 读取该文件（`-Cfg` 可换路径），命令行参数覆盖
  cfg；设置无头环境后常驻运行，Ctrl+C 退出并清理 junction。
  已实测：`run_server: map=mp_firingrange live=True …`，
  `[live] online: 32 cmds, client0 at (355 1371 0), clients=1`，
  `[live] step=256 … state=1`。
- 坑：PowerShell 变量名大小写不敏感，`param([string]$Cfg)` 与脚本里的
  `$cfg = @{}` 是**同一个变量**——初始化哈希表会把参数覆盖成哈希表，
  导致 cfg 永远读不到。哈希表已改名 `$conf`。

### 12.45 GSC 缺口评估（P0-2，结论：暂不执行脚本）

- 现状：GSC 只编译不执行（宿主跳过客户端/游戏初始化路径）。因此
  `node_*` 等脚本 spawn 函数不会运行，宿主用“过滤 node_* 实体”
  （§12.41）替代；地图脚本、script_model 逻辑、AI/寻路均不跑。
- 要真正执行 GSC 需要：初始化脚本 VM、加载 gametype/地图 GSC、
  注册 spawn/内置函数表、把服务器 client 槽位接到 VM——相当于重走
  引擎的游戏初始化链，且会与宿主现有玩法模型（回合/计分/重生/武器）
  重复/冲突。
- 结论：**维持宿主玩法模型，不执行 GSC**；node_* 过滤保留。若将来要做
  AI/机器人或必须依赖地图脚本，单独立项做 VM bring-up（先只读执行
  spawn 函数，再逐步放开）。

**12.43 补充（firstfault 新数据）**：打开 `[firstfault]` 的 edi/esi 后，
首故障是 memcpy SSE 路径（0xC4CFFF `movdqa [edi],xmm0`），
`edi=0x26B71400`（目标）、`esi=0x15837550`（源，dump 堆地址）、
`ecx=0`。backing 随后按 **1 MB 步长**逐块映射 0x26B70000、0x26B80000 …
（`[backing] mapped … for access …+0x400`），说明这是一次写入
dump 期堆缓冲的大块传输（目标/步长随堆布局变化），最终在 0x27B73000
（0x3000 保留页之后）无法按 64 KB 粒度提交而崩溃。结论不变：
需要 zone 块尺寸/目标缓冲分配来源的进一步分析。

### 12.46 背景噪声归因（P2，2026-12-05）

- 日志里大量的 `0 err=3 site=0x00C513D9 path=...iwi/model` 来自
  `cfa_hook`（CreateFileA 追踪器）：每个缺失资源会按 8 条搜索路径各打一行。
  缺失的 iwi/模型是零售客户端从 IIPS 流式加载的资源，本宿主只有地图 .ff，
  引擎回退到默认贴图——**实测无功能影响**（80/87 图可载、live 正常）。
- 处理：追踪器默认只记录 `.ff`（zone）打开，`OL_CFTRACE=1` 恢复全量。
  highrise 单次日志 **~900 KB → ~170 KB**，回归 22/22 不变。
- 其余噪声（`[matfree] drop`、`[ifsopen]`）量小且有用，保留。

**12.43 再补充（引擎 set-loader 路线）**：试过不走 host 的
zone-queue/finalize，而让引擎自己的 zone-set loader 0x49E160 加载
（去掉 OL_SV_NOZONESET/OL_SV_ZONEQUEUE）：能进到 zone 表，但随后
`[probe] fault code=0xC0000096 at=0x1336E82C`（特权指令），
该路线不可用（与既有注释一致）。7 张 DLC 图仍按“待 zone 块尺寸分析”记录。

### 12.47 回归扩展到 24 项 + Com_Init 偶发故障归因（2026-12-05）

- `run_regression.ps1 -Iips` 新增 `live_iips_cargoship`、`live_iips_boomtown`，
  现在共 **24 项**（默认 19 + 5 个 IIPS live 场景），实测 **24/24 PASS**。
- Com_Init 偶发故障（0xC4A7A1，`cmp byte [eax],0` 的 strlen）归因：
  `[p77] ra=0x109F0014` —— Com_Printf 被一个**垃圾返回地址**调用（dump 堆
  地址），随后 vsnprintf 把坏指针当 %s 走 strlen → 读未映射页。
  每约十次连续 probe 出现一次；无法从宿主侧安全修复（调用帧已坏），
  回归改为**最多重试 3 次、间隔 1.2 s**，实测稳定通过。

### 12.48 ★ 7 张 DLC 图全部修复（2026-12-05）

**根因 A：zone 图像暂存缓冲固定 1.5 MB（实际分配 3 MB）**
- 渲染侧解码器在 0xBEA90E 硬编码 `push 0x180000`，分配器 0xBF5530 按
  `arg*2` 分配（3 MB）。大 DLC 图的纹理解码写入 `base+0x300000` 之后，
  越过缓冲末尾进入未映射页（`rep movsd`/`movdqa` 0xC42847、0xC4CFFF）。
- 修复：`install_zonebuf_patch` 把 0xBEA90E 的立即数改成 0x1000000
  （分配 32 MB）。**默认启用**；`OL_ZBUFSZ=<bytes>` 改大小，
  `OL_NO_ZBUF=1` 关闭。日志：`zone image staging buffer 00180000 -> 01000000`。

**根因 B：IIPS 提取器与 .ifs 选择**
- 有些 .ifs 只有一个 fastfile（没有第二个 `IWff0100`），旧提取器直接
  `SKIP ... no closing IWff` → mp_suburbs / mp_hunted_spring 的 .ff 根本没生成。
  现在无闭合 magic 时提取到 EOF（引擎按块偏移读，尾部多余字节无害）。
- 选择 .ifs 时优先 token **完全等于地图名** 的文件：addon 变体
  （`ff_dlc255_zhunt_addon_mp_deathmarch_chap1_c_V13.ifs`，36 MB）比主图
  （35 MB）更大，旧逻辑会选错并写成 addon 名字 → `mp_deathmarch_chap1_c.ff`
  缺失。`setup_iips_cache.ps1` / `test_iips_maps.ps1` 均已修正。

**实测（逐图，带重试）**
| 地图 | 修复前 | 修复后 |
|---|---|---|
| mp_tunisia | FAIL | ✅ SV_Map returned（zone ready 650 ms） |
| mp_battlecity / _mountains | FAIL | ✅ |
| mp_nightshift_sh | FAIL | ✅ |
| mp_suburbs | FAIL | ✅（提取修复） |
| mp_hunted_spring | FAIL | ✅（提取修复） |
| mp_deathmarch_chap1_c | FAIL | ✅（选择修复） |
- 回归 24/24 PASS。`-All` 全量矩阵：**OK=84**，3 个 FAIL 全是 Com_Init 偶发 0xC4A7A1（mp_fallen_sh / mp_fav_tropical / mp_killhouse_sh），逐图重测全部 OK → **87/87 可载**。矩阵脚本重试也改为 3 次/1.2 s。

### 12.49 P2-9：87 张图全量 **live** 矩阵（2026-12-05）

**做了什么**：`tools\test_iips_maps.ps1 -All -Live -Seconds 12`，对 87 个地图
token 逐图跑完整链路：IIPS 提取 → zcache junction → Com_Init → SV_Map →
live 循环（walk.bin usercmd → PMove → 快照）。单图最多重试 3 次 / 1.2 s。

**结果（单遍，无人工补测）**：

```text
OK=87 total=87   （build\regress\iips_live_run.txt）
```

- 87/87 `SV_Map returned`；
- 87/87 `[live] online`（进入 live 循环）；
- 87/87 至少推进到 `[live] step=64`，多数到 `step=256..320`
  （后处理逐图扫描 `[live] step=N` 的最大值，无一步进为 0 的图）；
- 无 FAIL / NO-IFS；无 Com_Init 偶发故障需要补测（重试机制已覆盖）。
- 含 4 张 zm_、1 张 za_、2 张无 MP 出生点的战役图（mp_bridge 等 spawns=0），
  它们同样进入 live 循环。

**脚本强化**：`test_iips_maps.ps1` 的 live 判定从 `[live] online` 收紧为
**`[live] online` 且出现 `[live] step=\d+`** —— 只有循环真的推进才算 live 通过
（此前只看 online 会把“进了循环但一步没走”误判为通过）。本矩阵结果已用
后处理按同一判据复核。

**环境清理**：矩阵结束自动删除 `COD OL\main\zcache` junction；残留
`codol_dedi` 进程 0；缓存 87 个 .ff（2,823.8 MB）。

### 12.50 P2-10：IIPS 缓存清单 / 完整性 / 清理（2026-12-05）

新增 `tools\cache_manifest.ps1`（只读零售安装，只写 `build\iips_cache`）：

```powershell
powershell ... tools\cache_manifest.ps1            # 生成 MANIFEST.csv（名字/大小/SHA-256/来源 .ifs）
powershell ... tools\cache_manifest.ps1 -Verify    # 重新哈希并比对（CHANGED/MISSING/NEW）
powershell ... tools\cache_manifest.ps1 -Clean -WhatIf   # 列出无来源 .ifs 的陈旧条目
```

- 来源 .ifs 的选择规则与 `setup_iips_cache.ps1` / `test_iips_maps.ps1` 完全一致
  （token 精确优先，其次按大小）。
- 实测：**87 个条目，2,823.8 MB，stale=0**；`-Verify` → **0 difference(s)**。
- `-Clean` 只删缓存目录里的 .ff，不碰零售安装；默认 `-WhatIf` 建议先看。

### 12.51 P1-6（R9）玩法内容扩容：证据边界（2026-12-05）

**结论：在现有证据下不做“往表里塞武器”的扩容**，只做表内容校验。理由如下。

**证据盘点**

- `CODOL_SERVER_319_20261021\fixtures\common_mp_weapondefs_20261023.json`
  （1.09 MB）：890 条具名 weapon，其中 **18 条 firingrange 条目为
  `verified-offset`**（offset 在 common_mp zone 内核对过）。这 18 条已逐字节
  在 `ol_weapondefs_firingrange.inc` 里；加上 `g_host_extra` 的 5 条，
  当前表共 **23 条**，`ol_weapondef_find` 可全部查到。
- 客户端只认 **custom1 / custom2 两个背包**（真实 usercmd 上报 `W=309/106`；
  `equipment.c` 注释记录过把 1156/1157 动态 ID 写进槽位后客户端回退默认武器）。
  因此服务端**不能**凭空新增背包或槽位——快照里的武器 ID 必须是客户端
  认识的 stock base 索引。
- 客户端 loadout 定义在 **GSC 字节码**里（`.gsc.bin`），宿主按 §12.45 的结论
  不执行 GSC，拿不到“某张图允许哪些武器”的权威列表。

**本轮实际交付（可验证）**

- `ol_weapondef_selftest` 增加**全表内容校验**（23 条）：
  名字非空、计数/计时/伤害非负、六档伤害曲线随距离**不上升**
  （0 档继承上一有效档）。任何一行抄错都会让 `OL_WEAPON_TEST` 失败。
- 实测 18 条 firingrange 的伤害档全部单调（脚本预检 + 自测双重确认）。
- 重建后 `tail vsize=0x8F000` 不变；`OL_WEAPON_TEST` PASS；
  全量回归（`-Iips`）**24/24 PASS**。

**解除阻塞需要的证据**（任一）
1. 真实客户端会话里其它背包的 `usercmd.weapon` 上报值 + 对应武器显示；
2. 客户端 configstring / class 定义里的 loadout 表（可离线解析）；
3. 官方 pcap 或可执行的 GSC 源（非 `.gsc.bin`）。

在此之前**不发明武器数值、不新增背包**（延续 §12.35 的结论）。

### 12.52 Com_Init 偶发启动失败（0xC4A7A1）根因与修复（2026-12-05）

**现象**：连续/并发启动 probe 时约 10–20% 的启动在 Com_Init 阶段崩溃：
`fault code=0xC0000005 at=0x00C4A7A1`（CRT strlen）。回归/矩阵一直靠重试掩盖。

**复现**：并发 4 个 `run_probe.ps1 -MapName mp_zz_nonexistent` 循环，
曾出现 22/40 连续失败、5/32、3/24 等；单次启动几乎不复现。

**证据链**（`build\csg_*.out`、`build\iips_bc_em.txt`）：

- 失败序列固定为：`stage 0xBECB10`（wait renderer）→
  `[iat] cs first sight 081A52A0 lock=-1` → `stage 0x4F84DB`（Com_Error）→
  `stage 0xC40680`（longjmp）→ `stage 0x4FDAE1/0x4FDAE6`（打印 WIN_INIT_ERROR）→
  第二次 `0xBECB10` → strlen 崩溃。
- 新增的 Com_Error 消息转储（`ol_stage_mark` 在 0x4F84DB 处读 0x33E7958）
  给出确切消息：**`88 soundaliases/channels.def`**。
- 0x40E200 是 **sound-alias 初始化**（固定路径 0xDAF5D8，类型 0x24）：
  `0x49D3B0(type,name)` 发起加载（内部 `0x49CF30`）→ `0x49D3D0(type,name)`
  查 DB；查不到就 `Com_Error(2,"88 %s",path)`。注意 0x49D3D0 只是查表，
  **不会**发起加载。
- 成功/失败日志的分叉点：DB 查询内部 `0x49D4A3`（找到）vs
  `0x49D4D2`（bucket 为空 → 返回“未找到”）。
- **真正的门控加载是 `localized_code_pre_gfx_mp.ff`，不是
  `code_pre_gfx_mp.ff`**（后者在每次启动都 err=0 打开成功）：
  失败日志里 channels.def 的查询发生在 localized zone 打开之前；
  成功日志里 localized zone 先打开、查询再命中；修复后的救回日志
  （`saw3_6_4`）是“i=0 未命中 → localized zone 加载 → i=1 命中”。
- 结论：该 rawfile 由 `localized_code_pre_gfx_mp` zone 提供，zone 的
  rawfile 注册由 IFS worker 异步完成；机器繁忙时注册晚于这次查询 →
  查不到 → Com_Error。真实客户端因为渲染初始化耗时更长，天然躲开这个窗口；
  无头宿主启动太快，暴露了它。

**修复**（`src/ol_probe.c`，默认启用）：

- `ol_soundalias_wait()`：轮询 `0x49D3D0(type=0x24, name=0xDAF5D8)`
  （注意参数顺序是 **(type, name)**，反了会把 0x24 当字符串指针 →
  0x49C876 AV），**按墙钟最多 5000 ms**（GetTickCount，非迭代次数——
  Sleep(1) 实际约 15.6 ms/次），每次 `Sleep(1)` 让 IFS worker 推进。
  日志里的等待时长是真实毫秒（实测救回时 ~15 ms，即一个调度量子）。
- `install_soundalias_wait()`：在 **0x40E200 函数入口**（prologue
  `55 8B EC 83 EC 14`，6 字节）写 E9 → 运行时 stub：
  `pushad; call ol_soundalias_wait; popad; 重放 prologue; jmp 0x40E206`。
  `OL_NO_SAWAIT=1` 关闭。
  （不能钩 0x4FD619 调用点——那里已被 stage-marker 安装器占用。）
- 边界：若 zone 确实永远不加载（文件缺失/损坏），等待会超时，随后仍走
  原来的 Com_Error → 崩溃。**缺失资产仍然是致命错误**，本修复只消除竞态。
- 残余风险：0x49D3D0 内部经 0x49A820 等 DB 读锁（写者标志
  [0x26DF7B0] 的 Sleep(1) 轮询）；若写者永久卡住，单次查询本身没有超时，
  5 s 只约束“两次查询之间”。该锁由引擎正常持有，原路径同样要拿，
  故不额外处理。

**实测**：

| 场景 | 修复前 | 修复后 |
|---|---|---|
| 4 并发 × 12 轮（48 次） | 3–5/24 量级 | **0/48**，其中 7 次日志出现 `[soundalias] DB entry ready after N ms`（证明等待确实救回了本来会崩的启动） |
| 4 并发 × 10 轮（40 次，最终版） | — | **0/40**，3 次救回（15–16 ms） |
| 连续快速 40 次 | 22/40 | **0/40** |
| 全量回归（`-Iips`，24 项） | — | **24/24 PASS** |

**同时修正的 CS 惰性初始化**（`src/ol_iat.c`）：首次见到
`0x081A52A0` 时它的状态是 `debug=-1 lock=-1`（引擎静态构造器已初始化）。
旧代码无条件 memset+InitializeCriticalSection，若另一线程正好在用会破坏锁。
现在 `cs_is_initialised()` 要求 **DebugInfo == (void*)-1** 且任一字段非零；
dump 期烘焙的伪初始化（如 `0x081A5648`：DebugInfo=0x4F42B1B8、
LockSemaphore=0xFFFFFFFF）会被判为未初始化并安全重建——否则争用时
RtlpWaitForCriticalSection 会解引用陈旧的 DebugInfo。首次初始化用自旋锁
`g_cs_guard` 串行化，并用 `__finally` 保证异常时释放。
实测启动日志中这些 section 从 `initialised` 变为 `already initialised`，
回归不变。

**对 §12.47 的更正**：那里把 0xC4A7A1 归因为“Com_Printf 被垃圾返回地址
0x109F0014 调用、无法从宿主安全修复”，属于**已被取代**的旧判断。
0x109F0014 是 Com_Error longjmp 到作废帧后的表现；真正根因是本节的
soundalias DB 竞态，且已修复。

### 12.53 A1–A4：回归加固、8 客户端、--server 产品入口（2026-12-06）

- **boot_stress**（A1）：`run_regression.ps1` 新增 12 次连续快速启动
  （`-MapName mp_zz_nonexistent`，每次 8 s 上限），任一出现
  `[probe] fault code=` 即 FAIL。把 §12.52 的竞态修复变成永久回归；
  默认 19→21 项，`-Iips` 24→26 项。
- **live_clients8**（A3）：8 客户端模拟场景，断言
  `total=8` + `[live] online ... clients=8` + 8 实体快照
  `len=1[7-9][0-9]`（实测 184 B；4 客户端 129 B）。
- **`--server` 产品入口**（A4）：main.c 的 mode 3 不再返回
  “not implemented”，而是：
  1. `chdir_to_game_body()`：从 exe 路径推导
     `<project>\build\bin\..\..\..\COD OL` 并切换（找不到就保持原 cwd）；
  2. `set_server_defaults()`：写入与 `run_probe.ps1` 相同的 17 个
     无头默认变量（显式环境优先），地图默认 `mp_firingrange`；
  3. `OL_PROBE_LOG` 默认 `<exe 目录>\codol_server.log`（不写零售目录）；
  4. 进入 `ol_probe_run()`，常驻帧循环。
  **坑**：probe 用 CRT `getenv` 读环境，`SetEnvironmentVariableA` 设置的值
  不可见（CRT 在启动时拷贝了环境），必须用 `_putenv_s`。
  实测：从项目根直接 `codol_dedi --server`（无任何 OL_* 变量）→
  `[svmain] main-thread SV_Map returned`，12 s 后仍存活，
  `[svtick] n=76`、`[svrun] frames=256`，日志落在 build\bin。
  `run_server.ps1` 已改用 `--server`。
- **空间**：`--server` 代码使 tail 0x8F000 → **0x90000**（上限 0x98000，
  余 0x8000）。README/CHANGELOG 的当前值已同步（HANDOFF 历史章节保留旧值）。
- **文档一致性**（A2）：README 产物大小 241,590,272 B；回归 21/26 项；
  CHANGELOG 速查表 19/22 → 21/26、tail 0x95000 → 0x90000。
- **实测**：`run_regression.ps1 -Iips` → **total=26 failed=0**
  （boot_stress PASS "12 boots, faults=0"，live_clients8 PASS）。
- **验证注意**：`SV_Map returned` / `[live] online` / `[live] step=` 走
  **stdout**；`OL_PROBE_LOG`（wfile）里只有 `[stage]/[snap]/[slot]` 等。
  判断服务是否起来要看控制台/stdout，不能只看 `build\server.txt`。
  `0xC53388`（lmark=0x616F60）是已知可恢复的后台 fault——成功启动的日志里
  也会出现一次 `[livefault]`，随后照常 `SV_Map returned`。

### 12.54 A5：实体段按客户端读取器 0x671170 静态核对并修正（2026-12-06）

**审计方式**：42-agent workflow 反汇编读取器/解析 fixture/审计编码器，全部结论经独立验证。

**读取器确认（证据在 workflow journal）**：
- eType 取实体偏移 4，clamp 到 0x17；24 张表各 63 条 12 字节记录
  `{offset, codec(bits), hints}`；表指针 `[0xDA9330+eType*8]`。
- 跳号 `0x670CB0`：1 位（delta==1）或 0 位 + 3 位游程（块值 7）；首字段 index=delta-1。
- 字段读取 `0x6701D0` 按 codec 分派；`lastChanged` 6 位；
  主循环后还有一次 **hints==2 的第二遍**（0x671357），只有 eType 14 有 hints==2。

**发现并修正的编码器偏差**：
1. **clientNum/ground 缺 1 位 presence**：正 codec 先读 1 位（0=值 0），
   再读 8/11 位并与基线异或。新实体 force=1 → 基线为零，写原值即可，
   但 presence 位必须写。已补。
2. **eType 13/15/14 的 origin codec 不是通用浮点**：
   eType13 x/y/z = 原始 32 位（-61/-60/-59）；eType15 x/y 原始 32 位、
   z 走通用（-81）；eType14 x/y/z = 压缩浮点（-64/-63/-62）。已按
   `(eType, offset)` 分派。
3. **lastChanged** 改为“实际写出的字段的最大 index”，且 eType 用 `raw[4]`
   （客户端读的字节），不再用 `e->type` 和全表。
4. **非 raw 路径的 put_u8** 会把字节追加到尾部而破坏位流，改为 `bw_bits(8)`。
5. **eType 14 实体整体跳过**：hints==2 的第二遍读取对 -64/-63/-62 可能
   依赖客户端基线，宿主没有 per-client 基线，写一次会整体错位；
   因此不发送 eType14 原始实体（记录在案，不是静默丢）。

**黄金向量处理**：`OL_SNAP_REF_ENT0` 来自冻结参考实现，而参考实现同样缺
presence 位（客户端语义错误）。因此实体帧不再与它逐字节比较；无实体的
FIRST/LATER 仍逐字节比对。实体编码改由**读取器语义的独立解码**
（`snap_entity_case`）验证：eType 0/1/13/15/21/23 各一条，
断言字段 index 序列、presence 位、origin 值、终止符 2047 与**总位数完全一致**。

**实测**：`OL_SNAP_TEST` PASS（6 eType 往返 + eType14 跳过）；
`entity eType1 len=101`；全量回归（`-Iips`）见 SUMMARY。
**空间**：tail 0x90000 → **0x92000**（上限 0x98000，余 0x6000）。

**顺带修掉的 IIPS 偶发失败**：A5 第一次全量回归里 mp_nuked/mp_dome 两次
`engine exit(-1)`，日志显示引擎直接开 `main\mp_nuked.ff` err=2（没走
zcache shim）。单测复跑即过，属 junction/缓存瞬时状态。
`setup_iips_cache.ps1` 现在在“已提取”与“刚提取”两条路径都验证
`main\zcache\<map>.ff` 可见，失效则重建 junction 并 exit 5；
`run_probe.ps1 -IipsCache` 在 setup 失败时直接退出 3，不再静默继续。

**未闭合**：真实客户端实机验证（需网络解冻/授权）；eType14 的基线相对
第二遍编码需要 per-client 基线跟踪，当前不支持。

### 12.55 A7：空间预算门、IAT 计数修正、日志清理（2026-12-06）

- **tail 预算门**：`tools/merge_host.py` 在合并前检查 `tail vsize`，
  超过 0x98000 直接 `SystemExit`（原来只打印，超限会产出无法启动的 exe，
  Com_Init 在 0xBECB10 失败）。当前 0x92000，余 0x6000。
- **IAT 计数**：`src/ol_iat_table.h` 的 `OL_ENGINE_IAT_COUNT` 手写 380，
  实际表有 **383** 条 —— 最后 3 个槽（0xCA8754 CoInitialize、
  0xCA8758 CoTaskMemFree、0xCA8760 CoInitializeEx）从未绑定。改为
  `sizeof(kEngineIat)/sizeof(kEngineIat[0])`；启动日志
  `[iat] bound 414, failed 0`（原 411），SV_Map 正常。
- **日志清理**：删除 build 根目录 73 个 ≥1 MB 的历史 `probe_*.txt/.out`，
  回收 **1.8 GB**（build 总大小 5.1 GB → 3.3 GB，其中 2.8 GB 是
  iips_cache 数据）。`build\regress\`、`build\bin\`、`build\iips_cache\`
  与 flake 证据（csg_*/csd_*/saw*）保留。

### 12.56 A6：背景 fault 与 protector thunk 定性（2026-12-06）

**审计方式**：3-agent 静态分析 + 8 个独立验证（全部确认）。

- **0xC53388**：不是拷贝，是 CRT 的 SSE2 `memset`（`movdqa [ecx+0x60]`），
  调用链 `SV_SpawnServer(0x6172E0) -> SV_InitGameProgs(0x616F60) ->
  0x456510 -> CM_LoadMap(0x662D90) -> 0x662D20 -> Win_Hunk_Allocate(0x768230)`，
  清零 0x293C 字节的 clipmap hash（目标 0x12EB7420）。根因是
  `Win_Hunk_Allocate` 对块尾不足一页的提交向下取整；VEH 的
  “commit 该页并重试”是安全的，**不要改成跳过指令**。
- **0xC42847**：引擎 memcpy 的 `rep movsd`，来自 DXT 解码
  `0xBE8900`（0xBE898E/0xBE89AA）。0xBEA90E 的 zonebuf 补丁
  （0x180000→0x1000000）并不约束这次拷贝（目标在渲染图像池，每槽
  0x800000）；审计确认捕获到的那次是**真实的写越界**（解码走完 16 MB
  两个池后写越 0x27B70000，backing handler 也无法提交）。
  **当前构建/87 张图的回归日志里已不再出现该 fault**（最近 4 小时 17 份
  日志中 `[livefault]` 与 `[backing] mapped` 均为 0），但越界风险对其它
  内容仍在；彻底修复需按真实 zone 图像尺寸分配池或给解码加容量检查
  （未做，记录在案）。
- **0xBEC967**：渲染命令静态 arena 的按需提交 fault（0x2D300000 区间）。
  宿主已在启动时提交 0x2D000000..0x2D800000；**最近 4 小时的 17 份回归
  日志中已不再出现**任何 `[livefault]`，无需再改。
- **0x5BF3E0**：不是普通 thunk，而是保护器把函数入口前 5 字节改成
  `call 0x569B2019`（保护器模块不在镜像内）。原始 prologue 为
  `55 8B EC B8 00 20 00 00 ...`。宿主 `OL_STUB_5BF3E0`（opt-in）把它改成
  `xor eax,eax; ret`，调用者栈安全、返回值未使用；被 stub 的是客户端
  断线/状态例程，服务端路径本就不应执行。**保持 opt-in stub**，不恢复
  prologue（恢复会在被调用时执行客户端逻辑），文档化为“有意跳过”。
- **DB 读锁单次查询无超时**（§12.52 残余）：评估结论是**不改成辅助线程
  超时**——让非主线程调用引擎 DB 会引入新的线程安全风险；该锁由引擎正常
  持有，原路径同样要拿。保留文档化风险。
- **实测**：最近 17 份回归日志 0 个 `[livefault]`；全量回归 26/26 PASS。

---

### 12.57 代码审查与 P0/P1 修复（2026-12-07）

完整审查报告：`analysis/CODE_REVIEW_AND_PLAN_20261207.md`（7 维度 + 4 专项，
逐条回代码/反汇编核对；被证伪项也记录在案）。

**确认并修掉的缺陷**
- `log_box()` 栈溢出（`head[96]`、caption 上限 120）：按剩余空间截断。
- D3D 空实现 ABI：swapchain `Present` 5 参、`GetBackBuffer` 5 参且返回 fake
  surface；2D/体积 `AddDirtyRect/Box` 2 参；立方体 `GetLevelDesc` 4 参
  （立方体 `AddDirtyRect` 本身是 3 参，保持不动）；`GetVolumeLevel` 改 E_FAIL。
- playerState 缓冲：主/2P/`ol_run_pmove` 由 0x420 改 0x4000 堆分配。反汇编
  证据：`0x407FA7 mov ecx,[edi+0x3918]`、`0x407FD1 mov eax,[edi+0x3888]`，
  且 +0x3918 的值被用作位数组索引。
- `-Clients N` 差一：client 1 未 join，实际只跑 N−1 个；回归断言改精确
  快照长度（2P=114、4=143、8=198）。
- `out_origins` 按客户端槽位 `i*3`（原为重生序号 `n*3`）。
- IAT：按 `offline_identity.csv` 移除 `0xCA80FC`（真实为 GetStartupInfoW）
  与 `0xCA82E4`（真实为 GetModuleHandleW）的 kExtras 错误覆盖；写边界收紧
  到 `0xCA8764`（`__xc_a` 起 0xCA8768）。启动日志 `[iat] bound 412, failed 0`。
- `ol_filter_node_entities` 分配改 `ln + ln/2 + 8`。
- `ol_pe_info` 校验节表在 size 内与 `SizeOfHeaders <= SizeOfImage`；
  `tls_runtime_check` 先校验 idx 再索引；boot 的 VirtualProtect 失败改为 WARN。

**产品化**
- `codol_dedi --server` 读取 `<project>\dedicated.cfg`（行内 `#` 注释、
  map/iips_cache/live/cmd_file/cmd_key/time_limit/score_limit/restart/clients/log），
  支持 `+set <key> <value>` 与 `+map <map>`，CLI 优先于 cfg，显式环境变量优先。
  cmd_file 无 key 时默认 `1234ABCD`；启动打印 `cfg : live=... cmd_file=...`。
- `run_server -IipsCache` 设置 `OL_IIPS_CACHE=1` 并检查 setup 退出码。

**测试可信度**
- 回归：失败尝试日志保留 `<name>.attemptN.out`、重试通过标注；boot_stress
  删旧日志并要求 `[svdrive] dvars set: mapname=...` 正向标记；源码比 exe 新
  时 `exit 4`（`-AllowStale` 可绕过）；`Clear-OlEnv` 清空全部 `OL_*`；
  补生成 `walk0.bin`；临时 cases 文件用 GUID 唯一名并删除。
- 矩阵脚本：排除 fault/FATAL、Live 要求 `step>=64`、失败 `exit 1`、
  junction 清理进 finally；`setup_iips_cache` 校验提取退出码、拒绝删非
  junction；`run_probe` 校验 cmd_file 存在、不再全局 kill；`run_server`
  传播退出码；`cache_manifest -Clean` 在 IIPS 目录缺失时拒绝；
  `gen_entity_field_map.py` / `gen_usercmd_stream.py` 路径改为工程相对 +
  `CODOL_REF_DIR` 覆盖；`merge_host.py` 原子替换。

**实测**：最终构建 241,602,560 B、entry 0xE601F4B、tail 0x92000；
`run_regression.ps1 -Iips` 26/26 PASS（boot_stress 12 boots faults=0）；
`--server` 读 cfg 后 `[live] online`/`[live] step=64`；
`run_server -Map mp_nuked -IipsCache` → `SV_Map returned` + `[live] online`。

**仍未做**：eType14 per-client 基线跟踪、多客户端 playerState 快照状态、
同进程换图、DXT 解码容量门；网络层/真实客户端/PvE 仍冻结或需授权。

---

### 12.58 P1：per-client 快照 + eType14 origin 修正（2026-12-07 第三轮）

**取证方式**：4 方向静态工作流（eType14/多客户端/换图/DXT），每方向独立对抗复核，
10-agent；只有两项被判定“证据硬、可离线验证”，本轮只做这两项。

**已落地**
1. **per-client 快照**
   - `codol_snap_equip_t` 新增 `client_num`；快照 idx59 由常量 0 改为接收者槽号。
   - live 快照块改为“实体段构建一次 + 每个 connected 客户端各建一帧”：
     位置/速度/视角取 `players[ci]`，装备/ADS/stance 取 `clients[ci]`，
     `first` 每客户端独立（新增 `codol_snapshot_set_no_prime` 防止 ci>0 消耗
     blob priming 预算）。日志：c=0 保持原 `[snap] step=...` 格式，
     c>0 打印 `[snap] c=N step=... len=...`。
   - client1 引擎初始化抽成 `ol_live_init_client1()`；`-Clients N`（N>=2）
     现在也推进 client1（此前只 join 不模拟，实体冻结在出生姿态）。
     2P 路径的出生点保持原值（600,1371,0）；-Clients 路径复用 join 姿态。
   - 实测长度：4 客户端 c=0=143、c=1..3=144；8 客户端 198/199；
     2P 115/116（clientNum 非零多 1 字节是协议本身的 presence 位）。
     回归 `live_clients4/8` 增加了 `c=3/c=7` 帧与精确长度断言。
2. **eType14 origin 紧凑编码修正**
   - `bw_origin_codec` 的 eType14 紧凑分支漏了 `^0x1000`：按读侧
     `0x670C4D..0x670C59`（ftol(base)+0x1000; xor; -0x1000），零基线必须写
     `(iv+0x1000)^0x1000`。原实现会解出 `iv-0x1000`。
   - 新增 `snap_etype14_origin_case()` 往返测试（iv=100/200/30/-1/-4096/4095/0/1/-2）。
   - raw eType14 实体**仍然整体不发送**（pass2 语义未启用），线上字节不变。

**工作流判定为“需更多证据、本轮不做”**
- eType14 pass2 启用：第二遍只重读 hints==2 且 idx<lastChanged、无 skip 位；
  eType14 有 **11 个** hints==2 字段（idx1..11，不是 12）；`newEntity=1` 不保证
  零基线（客户端同号实体从上一帧取 from）。另 5bit+8bit 紧凑 origin 的字节
  对齐（0x66E840 与 0x66EA10 混用）静态未闭合，需真实 eType14 快照 golden
  或逐指令状态模拟。
- 同进程换图：`SV_Shutdown`(0x6175C0, **ret 4，调用后不得 add esp**) 可清场，
  但 CM_LoadMap 主查找用 `level+0x1c`，而 0x456510 只写 `level+0xac/+0x6c`；
  必须先证明第二张图的实体串真的换掉，且 headless 下渲染/CL 关停安全。
- DXT 容量门：越界归因仍未闭合（0xBE898E/0xBE89AA 的探针有 cnt<64 上限），
  先扩大归因日志，再做 opt-in 告警门；不得默认截断。

**实测**：最终构建 241,602,560 B、entry 0xE601F4B、tail **0x92000**；
`--selfcheck`/`OL_SNAP_TEST` PASS；`run_regression.ps1 -Iips` 26/26 PASS。

---

### 12.59 换图 / DXT 的证据收集（opt-in，2026-12-07）

**SV_Shutdown 无头安全性（已证）**
- 引擎 `SV_Shutdown` 0x6175C0 用 **EDI 传 this（0xC7341D8）**，并有一个栈参数
  （callee `ret 4`，调用后不得 add esp）。
- 首次探测只压参数未设 EDI → `0x6175CA cmp byte [edi+3]` 在地址 3 上 AV；
  修正为 `push edi; push 0; mov edi,0xC7341D8; mov eax,0x6175C0; call eax; pop edi`
  后：`[shutdown-test] SV_Shutdown returned`，sv1/sv3/sv4 由 1→0，
  宿主 live 循环与进程继续运行（无 fault）。
- 结论：换图的“清场”一半在 headless 下安全；仍缺“第二张图名字/CM_LoadMap”
  一半（CM_LoadMap 主查找用 level+0x1c，0x456510 只写 +0xac/+0x6c）。
- 开关：`OL_SV_SHUTDOWN_TEST=1`（默认关）。

**DXT 归因（未闭合，且现有钩子会扰动启动）**
- 扩展了 `OL_ZCOPY_ALL=1`：记录块拷贝的 AllocationBase 并对 `d+n-1` 做
  VirtualQuery，跨分配块/未提交页即打印 `OVERRUN`（默认只打印越界与前 4 条样本）。
- 实测 mp_afghan（IIPS，缓存有效）：干净跑 `SV_Map returned` + `live step=64`；
  开 `OL_ZCOPY=1 OL_ZCOPY_ALL=1` 两次都在 col_map 解析阶段失败
  （`[cmload] NULL col_map`，随后 fault 0xC0000096 跳到模块 trampoline）。
  说明 0xC427F0 / 0xBE89xx 的 memcpy 钩子本身会改变启动时序/行为，
  **不能**用它在正常图上做归因。
- 下一步（未做）：改用 VEH/仅两个块拷贝点的轻量计数（无 printf、无每拷贝
  VirtualQuery），或先获取一个历史上真会触发 0xC42847 的构造样本再挂门。
  当前 `OL_ZCOPY_ALL` 仅作为诊断保留，默认关。

**回归**：上述改动全为 opt-in 分支，默认路径不变；最终 26/26 PASS
（见 SUMMARY.txt）。

---

### 12.60 同进程换图：实验成功（2026-12-07）

在 §12.59 的 shutdown 安全性之上实现了 opt-in 实验：

```
OL_SV_REMAP=<map2>   （默认关）
```

序列：第一张图 SV_Map 完成后 →
`g_sv_map=map2; ol_map_names_init()`（会重设 g_cm_name 与 mapname/ui_mapname 的
来源）→ `ol_load_zone_names()`（zone queue 3 条 + 0x49F4D0 finalize +
0x49F180 ready 轮询）→ `SV_Shutdown`（EDI=0xC7341D8, arg=0）→ 清
`0xC77ACC4`（90×0x28）、`sv+0x47900/0x47990`、world 指针/门 → 第二次 `SV_Map`。

**实测 mp_firingrange → mp_killhouse_sh**：
- `[remap] zone finalize 0x49F4D0(slot=21,'mp_killhouse_sh')`、ready flag=1
- 第二 SV_Map 返回；level 指针 0x0295FED4 → **0x0295FEF8**，
  实体串指针 0x16C5C910 → **0x19E277D0**（readable=1）
- 宿主从新实体串重解析出生点，live client0 origin 由靶场 (355,1371) 变为
  killhouse **(3596,-230)**；SV tick/snapshot 继续推进，无 fault。

说明“第二张图的名字/CM_LoadMap”这一半也走通了：`ol_force_cm_name` 用
`g_cm_name` 覆盖 CM_LoadMap 的回退参数，而 `ol_map_names_init()` 在 remap 前
已把它改成 map2，实体串随第二次 CM_LoadMap 替换。

已知边界：zone 槽只增不减（多次轮换会累积，~214 上限）；只测了两张 native 图
（未测 IIPS 图 remap）；round/live 状态在 remap 前若已开始需要额外清理。
回归新增 `live_remap`（默认 22 项 / -Iips 27 项）。

**SV_Shutdown 调用约定（再次强调）**：EDI=this，1 个栈参数，callee `ret 4`；
调用后**不要** add esp。只压参数不设 EDI 会在 0x6175CA 以 [edi+3] AV。

---

### 12.61 eType 位游标闭合 + DXT 容量门（2026-12-07）

**eType13/15/14 origin 的 payload 走“字节游标”，不是连续位流（已闭合）**
- eType13/15 raw32（codec -61/-60/-59）：`0x66EE10` 在 `+0x1c` 字节游标处
  读 4 字节（`0x66E760(dest,4)`），**不碰** `+0x20` 位指针。
- eType14 紧凑：5 位走位读（`0x66EC30` 带 push 5），高 8 位走
  `0x66ED70`（字节游标读 1 字节）。
- eType14 raw：2 个 flag 位走位读，4 字节走字节游标。
- 编码器已改为 `bw_bytes` 写这些 payload；自测读取器 `sbr_origin_for` 同步
  用 `sbr_byte` 镜像。`OL_SNAP_TEST` PASS。
- 结论：之前担心的“5bit+8bit 字节对齐”其实是**双游标语义**，不是补零对齐。
  这解除了 eType14 pass2 的一个阻塞点；pass2 的基线规则（from.eType /
  newEntity 特判）仍是未闭合项。
- eType13/15 的 entity 往返测试仍通过（字节布局改正后语义一致）。

**DXT 归因与容量门**
- `0xC427F0` 是 **memmove**：`0xC42804..0xC4280A` 对重叠区间跳
  `0xC429B0` 反向拷贝。探针必须用 memmove；用 memcpy 会破坏重叠拷贝。
- 即便如此，替换 `0xC427F0` 入口仍会让启动走不到 SV_Map（原因未闭合），
  因此 `OL_ZCOPY` 不再安装入口钩子；它只保留在 `OL_ZCOPY_ENTRY` 诊断开关。
- **仅块拷贝点（0xBE898E/0xBE89AA）的探针是启动安全的**。`OL_ZCOPY_SITES=1
  OL_ZCOPY_ALL=1` 实测：
  - mp_afghan：0 OVERRUN；
  - mp_highrise：**4 次真实 OVERRUN**：
    `d=2682FE00 n=400/800`（越 64KB 块 0x200）、`d=2684FC00 n=800`（+0x400）、
    `d=2686FA00 n=800`（+0x600）。写进相邻已提交分配区，所以不 fault，
    但会静默破坏相邻数据。
- `OL_DXT_GATE=1`（默认关）：越界时把 n 截断到“下一个 VirtualQuery region
  起点”（通用边界，不假设 64KB）。实测 highrise 4 次 clamp、afghan 0 次，
  SV_Map/live 均正常、无 fault。
- 仍未做：把 gate 做的截断验证到像素层面（会丢图像底部数据，但优先保护
  相邻分配）；是否默认开启需真实客户端画面验证后再定。

---

### 12.62 换图产品化：单次/延时可用，链式受限（2026-12-07）

**新增能力**
- `OL_SV_REMAP=<map2>`（单张图）：第一张图完成后切换。已验证
  mp_firingrange → mp_killhouse_sh、mp_firingrange → mp_nuked（IIPS）。
  切换后重解析实体串得到 64 个 spawn 点，宿主把已连接玩家标记为待重生，
  `ol_game_tick` 用新表重生（实测出生点随地图变化）。
- `OL_SV_REMAP_AFTER_MS=<ms>`：延时切换；实测 6000 ms 后切换、live 循环
  在切换前已跑 22 个 step、切换后继续。
- 配置：`dedicated.cfg` / `--server` 支持 `remap` 与 `remap_after`；
  `run_server.ps1` 透传；`run_probe.ps1` 新增 `-Remap` / `-RemapAfterMs`。
- 回归：`live_remap`、`live_remap_delayed`（默认 23 项 / -Iips 28 项）。

**链式（同一进程第二次切换）暂不支持（已实测失败，未纳入回归）**
- A → B → A（第二次换回已加载过的图）：CM_LoadMap 的 DB 查找落空
  （`stage 0x49d4d2`），`[0x77E1C98]` 仍为 0，随后 0x61704B 读 `[edx+4]` AV。
- A → B → C（第二张不同 IIPS 图）：zone 装载阶段 `engine exit(-1)`
  （第二次 zone set 注册/资源状态）。
- 推断：zone set / DB 的“已加载”状态在第二次 shutdown 后不完整；
  需要定位 zone set 注册表与 DB 引用计数的重置点后才能支持多轮换。
  当前产品口径：**一个进程只做一次换图**，多轮换请重启进程（配置可换）。

**其他**
- `[remap] shutdown enter/returned` 桩保留，用于定位后续多轮换问题。

---

### 12.63 链式换图根因定位（2026-12-07，未解决但有硬证据）

**CM_LoadMap 的两个路径参数（新增 OL_CMLOAD_DIAG 诊断）**
- 调用点 0x45680A `add edi,0x1c` → `push edi` = arg1；此前 `push esi` = arg0。
  实测 **每次 arg1（level+0x1c，主查找）都是空串**，CM_LoadMap 一直走
  arg0（level+0xac）回退路径。宿主 `ol_cm_wrap` 改写的是 arg0，与主路径无关。
- 回退路径名由 0x456510 用 dvar "mapname" 拼成 `maps/mp/<map>.d3dbsp`
  （字符串 "810"/"ui_mapname"/"maps/mp/%s.d3dbsp" 已核对）。

**链式失败的三个实锤**
1. A→B→A：第二次 shutdown 之后，DB 直查（0x49CF30 type 0x0F）
   `maps/mp/mp_firingrange.d3dbsp` 仍返回 0x02810380，但 CM_LoadMap 内的
   回退查找（0x49D3B0）在日志中先出现 `stage 0x49d4d2`（桶空），
   随后 `0x49DAD0` 对空指针做大小写比较 AV。说明 shutdown 后该资产
   在 CM_LoadMap 使用的名字表/桶里已不可见。
2. A→B→C（mp_dome）：zone 装载阶段 `engine exit(-1)`。
3. 最新一次 A→B→A 在 **第二次 `SV_Shutdown`（0x4EA7D0 → 0x61C140 槽循环）
   内部阻塞不返回** —— shutdown 不可重入。

**结论**：链式换图需要“可重入的 shutdown/zone 卸载”，这不是一个补丁能解决的；
当前产品口径保持“一进程一次换图”。下一步若要继续，需要：
- 找到 0x4EA7D0 在第二次调用时阻塞的具体槽/锁（加桩在 0x61C140 前后打印）；
- 或者改走“不 shutdown、只重置 sv+1/+3/+4 与 level”的路径（风险更高）。

**本轮附带修复**
- `ol_cm_wrap` 的 arg0/arg1 注释更正（pushad 后 [esp+36]=arg0）；
- 诊断调用改为 `pushad` 包裹（cdecl helper 会破坏 ECX=CM_LoadMap 的 this）。
- `OL_CMLOAD_DIAG=1` 时在 CM_LoadMap 入口打印两个路径名。

---

### 12.64 实体 from 基线跟踪（2026-12-07，工作流 high 置信度）

**客户端语义（逐字节确定）**
- 实体数组 0xC89E050（步长 0x118，number 在 +0）只在关卡重置
  （0x5BEC9A，memset 0x46000）时清空；`newEntity` 位在匹配之后才被读
  （0x6711C7），**不会**清槽也不会阻止命中。同号同 eType 的第二帧必然命中
  0x471332，from = 上一帧该槽。
- arg4（零基线）规则（0x6712F5..0x67131B）：`from.eType != to.eType` →
  arg4=1；否则 `newEntity!=0 且 codec∈[-83,-78]` → arg4=1；否则 arg4=0
  （基线 = from + 字段偏移）。
- 正 codec 解码 = 写入位 ^ 基线（0x66FE30 的 and/xor）。origin codec
  -83/-82/-81 也在 [-83,-78] 区间，因此**新实体**的 origin 走零基线特例；
  而同类型 from 存在时走 from 基线。

**由此确认的宿主缺陷**
- 旧实现每帧 newEntity=1 + 绝对量：origin 被零基线特例保护（位置本身没错），
  但 **clientNum（codec 8）与 groundEntityNum（codec 11）不在特例区间**，
  客户端按 `写入位 ^ from` 解码 → `ci^ci=0`、`2046^2046=0`。clientNum 变 0
  会让客户端把实体认成 0 号槽/绑错玩家，是“看不到实体/等待玩家数据”的
  候选因（活体链路冻结，标 uncertain）。

**本轮实现**
- `src/ol_snapshot.c`：
  - 新增每客户端（8 槽）每实体号（2048）的上一帧 280B 基线表，**堆分配**
    （8×2048×292B 会把 tail 撑到 0x513000）。
  - `bw_write_entities`：同号同 eType → newEntity=0、用 from 基线；
    否则 newEntity=1、零基线；写完回存。
  - `bw_write_entity_fields`：origin 用 from 基线；clientNum/ground 写
    `cur ^ from`；`bw_origin_codec` 增加 baseline 形参。
  - 新增 `codol_snapshot_entity_baseline_reset()` / `_set_baseline_slot()`；
    remap 时调用 reset（对齐客户端 0x5BEC9A）。
- `src/ol_probe.c`：per-client 帧构建前 `set_baseline_slot(ci)`。
- 自测新增 `snap_entity_two_frame_case`（帧2 newEntity=0、origin delta=0、
  clientNum/ground XOR 往返）；eType1 帧2 现在合法地更短（101→99）。
- `OL_SNAP_TEST` PASS。

**未证风险（记录）**：通用 origin 的 16 位居中形式用
0xC7AF6C8/CC/D0 三个中心常数，超出 image_best.bin；宿主按 center=0 编码。
若真实 mapCenter 非零，首帧大坐标（如 -572/-116）的 16 位形式会解错。
7 位 delta 形式不受影响。需真实客户端或运行期读这三个常量确认。

---

### 12.65 eType14 pass2：实现但默认关闭（2026-12-07）

**已实现（`OL_SNAP_ET14_PASS2=1` 开启，默认关）**
- 从镜像 0xDA57D8 抽出 eType14 的 11 个 hints==2 记录
  （idx1..11：off 24/28/32/156/36/40/16/12/20/88/64，
  codec -64/-63/-62/10/-80/-80/-72/8/-71/5/-79）。
- `bw_et14_pass2()` 在 pass1 之后按记录顺序写第二遍（无 skip 位）：
  origin 复用 bw_origin_codec；正 codec presence+N 位 XOR from；
  -80/-71 写 4 字节；-72 有 from 时写 9 位 delta；-79 写 2+2 位零形态。
- 自测 `snap_entity_pass2_case()` 走 pass1 + pass2 全程。

**为什么默认关闭**
- 客户端 pass2 的载荷是**双游标**流：5 位走位读（0x66EC30），高 8 位与
  -80/-71 的 4 字节走字节游标（0x66ED70 / 0x66EE10）。自建读取器无法证明
  这种交错与真实客户端一致（本地实验在 -80 的字节游标处失步）。
- 项目原则：不经真实客户端验证的线上字节不得默认启用。默认仍整体省略
  eType14（原已验证行为），实验路径的失败只打印、不致命。

**已顺带修复的真实编码 bug**
- `-72` 的“bit0=0 + 8 位 delta”若写成 bw_bits(0,1)+bw_bits(d,8)，bw_bits
  只在字节边界同步 bit，导致读写状态错位；改为一次 bw_bits(d,9)。

**结论**：eType14 的完整支持需要一次真实客户端抓包（含 eType14 实体的
快照字节）来定死双游标交错；在此之前保持 omit。

---

### 12.66 链式换图打通 + mapCenter 闭合（2026-12-07）

**mapCenter（已闭合）**
- 通用 origin 的 16 位居中形式用 0xC7AF6C8/CC/D0；0x472BE0 的解析器按
  `[0x77D8260]`（地图/playerModel 索引）从表 0xDA9808 取字符串，用
  "%f %f %f"（0xDB4408）解析到这三个常量，再复制到 0x33E7910/14/18。
- 运行时实测：`flag(0x77D8260)=0xFFFFFFFF` → 解析器走 0x472C3A 分支，直接
  使用 0xC87A48C 处的字符串（内容为空/零）；三个常量与 0x33E7910 均为 0。
- **结论：宿主按 center=0 编码是正确的**（此前“未证风险”解除）。

**链式换图（A→B→A：结论作废，见下方更正）**
- 上一轮的”第二次 SV_Shutdown 阻塞”是超时误判：实测第二次 shutdown 正常返回。
- 真正的失败点是换回已加载图时 CM_LoadMap 的回退查找把 [0x77E1C98] 留成 0，
  随后 0x61704B 读 `[edx+4]` AV。
- ~~修复：在 0x617045 处记录最近一次非空 level 指针；remap 场景下若
  [0x77E1C98] 为空且该指针仍可读，则回填（该图的 CM/实体数据仍存活）。~~
- ~~实测 A→B→A：2 次 SV_Map 均返回、0 fault、live 循环继续并在新图重生
  （`[live] respawn client0 at (4060 1210 53)`）。回归新增 `live_remap_chain`。~~
- **更正（2026-12-07 夜）**：上面这条”已打通”是**三次尝试里侥幸过一次**。
  重跑时第 1 次尝试卡在第二次 SV_Shutdown，第 2 次崩在
  `0x665A19 mov esi,[ecx+eax*8]`（ecx=0x77E1C58，即**另一张图**的 CM 平面/节点
  全局）。根因不是”回填 level 指针”能解决的：CM 的平面/节点数组是**单图全局**
  （0x77E1C58 / 0x77E1C98），换图后它们指向新图，旧图 level 指针已经不能配着
  旧 CM 数据用。回填等于把两张图的数据混用，属于未定义行为。
- > **2026-12-08 更正**：本条"一个进程只支持一次换图"已过时。zone 释放落地后，
  > A→B→A、A→B→C、4 图轮换均进回归并通过，CM 每次重建，见 **§12.71**。
- **现行做法（12-07 当时）**：`g_last_level` 回填补丁已**删除**，`live_remap_chain` 已从回归
  移除。**一个进程只支持一次换图**（`live_remap` / `live_remap_delayed` 覆盖）。
  要支持链式换图，必须先做到”每次换图都完整重载 CM（含 zone/节点/平面）”，
  那是另一个量级的工作。
- 限制：zone 槽仍只增不减；第三次切换到”另一张未加载图”未验证。

---

### 12.67 GSC VM 静态映射（2026-12-07，用户指定必做项）

**交付**
- `tools/gen_gsc_vm_map.py`（生成器）→ `src/ol_gsc_opmap.inc`（生成物，
  240 项 + 两个 FNV 哈希）；`src/ol_gsc.c`（运行期校验 + 静态解码器）；
  `analysis/GSC_VM_STATIC_MAP.md`（完整说明）。
- 回归新增第 10 项 `OL_GSC_TEST`：从**已加载镜像**重算表哈希与 handler 哈希，
  与生成值断言相等；同时断言 13 个关键 opcode 的操作数宽度和越界拒绝。

**已钉死的事实**
- 解释器 0xA41F70；取指循环 0xA41FF0；分发 0xA4200E
  `jmp [ecx*4+0xA435F4]`；表 0xA435F4，opcode 0x02..0xF1（240 项）。
- 指令 = 1 个 32 位字（低字节 opcode）+ 0..N 个 32 位操作数字；宽度由每个
  handler 对 ESI 的净增量推出（178 个有 handler、62 个空操作、7 个数据相关）。
- 关键宽度：0x04/0x08/0x0C/0x40/0x58/0x5E/0x62 = 1；0x4C/0x80 = 2；
  0x43 = 3；0xEF = 4；0x10/0x19/0x1A/0x1B/0x33/0x34/0x52 = 数据相关。

**同时更正 HANDOFF §12.3 的一处误判**
- §12.3 说”GSC 只编译不执行，程序缓冲 prog_count=0”，这对**本宿主**成立，
  但结论”编译产物在 .gsc.bin”是错的：`_PLAINTEXT_PROJECT` 抽出的 t036
  `.gsc.bin` 解压后是 **GSC 源文本**（`#include maps\mp\_utility;`），
  3.19 在运行期用 0x4A0060 从源码编译。所以不存在”直接喂字节码”的离线验证。

**未闭合**：builtin 注册表（id→C 函数）无权威表；opcode 名字表缺失；
真实执行 GSC 需要 zone 运行期资产。

**2026-12-08 补充（静态反汇编，P3）——更正 0x40/0x43 命名**
- handler = `0xA40000 + hoff[op-2]`：0x40→`0xA42720`，0x43→`0xA42781`。
- **0x40 不是 callbuiltin1**：读 1 字 id → `0xA06750(ebx,id)`（thiscall），
  后者经 `[vm+0x110]->+0x60` 对象调 `0x994120` 生成值，以类型 0xC 压值栈
  （`[esi+0x24]+=0x10`）。语义是"按 id 生成/查找对象并压栈"。
- **0x43 是函数调用**：3 字 → `0xA41E30`：`0x9FFCC0` 建调用帧 →
  **`0x9F4A80` 按 id 在 VM 对象内解析被调函数** → **`0xA41CD0` 执行调用**。
  兄弟例程 `0xA41EB0` 从 `[obj+0x4C]` 取方法，缺失时报错码 0x40B。
- 0x41/0x42（`0xA42733`/`0xA4276F`）：`0xA28EB0`/`0xA29150` 解析 +
  `0xA3A8F0` 帧检查（失败跳 `0xA435BF`/`0xA435C5`）。
- **结论**：没有静态 id→C 函数表；函数在运行期注册进 VM 对象，这解释了
  镜像里找不到 builtin 名字串。下一步需运行期插桩 `0x9F4A80`
  （记录 id 与返回的函数对象），且仅在真正执行 GSC 时才会命中。
  `src/ol_gsc.c` / `GSC_VM_STATIC_MAP.md` 中 0x40/0x43 的注释名待改。

---

### 12.68 导航图在大地图上是 0 节点（已修，实测）

**现象**：`-Clients 4 -Bots -IipsCache -MapName mp_highrise` 打印
`[nav] graph: 0 node(s)`，Bot 全在原地。

**根因**（src/ol_probe.c，0x617045 spawn 处理器）：大地图（lump 实体数 > 1900）
会先走 `ol_filter_node_entities`，把 `node_*` 全部丢掉并用过滤后的 lump **替换
`es`/`ln`**；而导航图构建写在过滤之后，用的正是替换后的指针。注释当时写的是
"before it is filtered"，与实际代码相反。highrise 实测 2856 → 1025
（1831 个 node_* 被丢），所以图必然为空。

**修复**：在进入过滤分支之前保存 `nav_lump`/`nav_len`，导航图从**原始** lump 建。

**实测（修复后）**：`[nav] graph: 1831 node(s) from 311637-byte lump`；
client0 从 `(-1584 6000 3248)` 移动到 `(-1553 6274 3248)`（约 275 单位），
Bot 真正在图上走。

**顺带**：`live_nav_bots` 只跑 mp_firingrange（876 节点，实体数 < 1900，
不触发过滤），所以这个 bug 一直没被回归发现。见 §12.69 的补测建议。

---

### 12.69 链式换图根因（静态定案，2026-12-07 夜，未实施）

> **2026-12-08 更正**：本节"链式换图当前不可用"及 map_ents 池上限 2 的推断已被
> §12.70 实测（运行期 limit=128）和 §12.71（4 图轮换 CM 每次重建）取代。仅作历史。

> 来源：只读静态审计（5 个 agent，未运行游戏）。与 §12.66 的更正一致：
> 链式换图**当前不可用**，且"回填 level 指针"是错的方向。

**关键更正**：`[0x77E1C98]` **不是 level 指针**，而是 0x77E1C00 起 0x100 字节
"当前碰撞/地图状态块"的第 0x98 字节；整块只由 `CM_LoadMap` 0x662D90 的两处
`rep movsd`（主路径 0x662E1C、回退 0x662E41-0x662E58）从 col_map_mp 资产的
+0x98 拷入，并被 type=0x0F 资产的析构回调 **0x49B8C0**
（`memset(0x77E1C00,0,0x100)`）整体清零。它实际指向的是 **map_ents 资产**
（结构 `{name@+0, entities@+4}`），不是 level。

**A→B→C 的 exit(-1) 根因**：`map_ents` 池只有 **2 个节点**
（`0xE5C110[0x13]=2`，池头 `0xE5C3F0[0x13]=0x0295FED0`，步长 0x24）。
第三次 zone 装载需要第 3 个节点 → `0x49C620` 返回 0 → `0x49AB10`
WIN_EXCEEDED_LIMIT('map_ents', 2) → 消息框 → `exit(-1)`。
证据：`build/chain3.txt` 的 `[msgbox] site=0x0077FB5B text=超出2 'map_ents' 资源限制`。

**为什么旧图不释放**：`SV_Shutdown` 0x6175C0 从不调用引擎的 zone 全卸载
`0x49F9F0`（后者会对每个 zone 调 `0x49F4D0(idx,0)` 摘链+归还池节点）；
它只调 `G_Shutdown 0x4EA7D0`、0x620B90、0x75DF70。所以换图之间旧图资产与池
节点既不释放也不清零。zone 槽计数 `[0x1E2ACF4]` 全镜像无任何递减。

**A→B→A 的 AV 根因**：第三次 CM_LoadMap 拷贝执行了（无 `[cmload] NULL`
记录），但拷贝源 +0x98 为 0 → `[0x77E1C98]=0` → `0x61704B` 读 `[edx+4]` AV。

**下一步（未做，需另行决策）**：在 remap 路径里显式调用 `0x49F9F0` 做完整
zone 卸载，或把 `map_ents` 池上限从 2 提到 ≥4；两者都改变引擎状态机，必须
先在隔离环境实测，且不得影响现有 26 项回归。

---

### 12.70 链式换图：从"崩溃"到"受控降级"（2026-12-07 深夜，实测）

> **2026-12-08 更正**：本节末尾"第三次加载碰撞数据没有真正重载"在当前代码已不复现
> （zone 释放后资产重新注册），见 §12.71。`CM not reloaded` 守卫保留作兜底。

> 承接 §12.69。本节全部结论有本轮实测日志（`build/remapABA*.out`）。

**实测更正了 §12.69 的两条静态推断**
1. 运行期 map_ents 池是 **head=0x01CDB528、limit=128**，不是静态表里的
   `0xE5C3F0[0x13]=0x0295FED0 / limit 2`。静态池地址是镜像里的初始化值，
   `CL_Init` 之后被换成运行期堆。所以"池只有 2 个节点导致 exit(-1)"不成立。
2. `[0x77E1C98]` 确实是 col_map 资产 +0x98 的拷贝，但它的值是 **map_ents 池
   节点的地址**（firingrange 0x0295FED4 / killhouse 0x0295FEF8），不是 level。

**A→B→A 的真实断点（本轮实测）**
- 第三次加载 firingrange 时，`col_map` 资产 0x02810380 的 **+0x98 已经是 0**
  （第一次是 0x0295FED4）→ `[0x77E1C98]=0` → `0x61704B` 读 `[edx+4]` AV。
- 原因：第三次加载复用了 **zone 槽 18**（`0x49ED40` 的"已存在则复用"分支），
  资产没有重新注册，`CM_LoadMap` 的 `rep movsd` 拷到的 +0x98 就是 0。
- 尝试用引擎自身的 zone 全卸载 `0x49F9F0`（→ 每槽 `0x49F4D0(idx,0)`）强制
  走"新槽"分支：**不可用**。卸载后引擎走到渲染侧路径，在
  `0x13503420` 触发 `0xC0000096`（特权指令）——无渲染线程的宿主承受不住。

**已实现的两层修复**
1. **按图缓存 map_ents 记录**（`g_me_rec`，8 项）：每次成功解析真实实体块时
   记下 `(mapname → {lv, ents})`；同一张图再次加载且 `[0x77E1C98]==0` 时恢复
   真实指针。实测：`77E1C98 restored from record 'mp_firingrange': 0295FED4`，
   第三张图的实体块解析出 **876 个导航节点**（与第一次完全相同）。
2. **CM 未重载守卫**：第三次 `CM_LoadMap` 复用了旧资产，`[0x77E1C58]`（CM 平面
   数组）为空；live 循环原本会在 `0x665A19` 崩。现在检测到
   `g_remap_next > 1 && [0x77E1C58]==0` 时打印
   `[remap] CM not reloaded after '<map>' (0x77E1C58 NULL): live simulation halted,
   world/spawns are loaded` 并停掉模拟，**不再崩溃**。

**回归**：新增 `live_remap_chain_guarded`，按顺序断言四个标记
（两次 switching → restored from record → halted）。

**仍然没做到的（如实）**：第三次加载的**碰撞数据**没有真正重载。
`[0x77E1C58]` 为空意味着碰撞/视线不可用。要做真正的链式换图，必须让
`0x49ED40` 走"新槽"分支并重建 CM——但直接全卸载会掉进渲染路径。可行方向
（未验证）：只在 remap 时把目标 zone 槽标记为未注册（改 `0x49F4D0` 的析构
调用为只摘链不析构），或按图缓存 col_map 资产 +0x98 并在 `ol_cm_wrap` 里
回填后再调用 `0x662D90`。

---

### 12.71 CM_LoadMap 拷贝源实测（2026-12-08，诊断，无行为改动）

> 新增 `OL_CMLOAD_DIAG=1` 输出：在 `ol_cm_wrap` 调 `0x662D90` 之前打印
> col_map 资产（`0x49D3B0(0x0F, arg1||arg0)`）地址、其 +0x98、资产 +0 名字，
> 以及块内 `[0x77E1C98]`/`[0x77E1C58]`。日志：`build/cmdiag_aba2.out`。

A→B→A（firingrange → killhouse_sh → firingrange），当前代码（含 zone 释放）：

| 加载 | 资产 | +0x98 | 名字 | 拷贝前 1C98 / 1C58 |
|---|---|---|---|---|
| 1 | 02810380 | 0295FED4 | maps/mp/mp_firingrange.d3dbsp | 0295FED4 / 1DDF84F0 |
| 2 | 02810380 | 0295FED4 | maps/mp/mp_killhouse_sh.d3dbsp | 0 / 0 |
| 3 | 02810380 | 0295FED4 | maps/mp/mp_firingrange.d3dbsp | 0 / 0 |

结论：
- §12.70 的“第三次加载 +0x98 已为 0”在当前代码**不再复现**：zone 释放后资产
  每次都重新注册（名字指针每次不同），只是池节点地址被原样复用。
- 拷贝前块为 0 是 `0x49B8C0` 析构清零的预期结果；SV_Map 返回后 level 有效。
- arg1（level+0x1c）在宿主路径上**始终为空**，实际都走 arg0 回退查找。
- 45 s 存活、live 到 step=1280、无 Com_Error / 回退标记。
- 由此 §12.70 末尾“按图缓存 +0x98 回填”方案**不再需要**。
- 回归：`live_remap_rot4` 的期望模式原写 `(4/4)`，而计数 `g_remap_next` 为
  0 起（最后一次打印 `(3/4)`），属测试模式错误；已改为 `(3/4)`，输出格式不变。
  全量回归 **29/29 通过**（`build/regress_cmdiag2.log`）。
- **碰撞数据确实每次重载**（`build/cmpost_rot4.out`，4 图轮换，75 s 存活）：
  `second SV_Map returned` 行新增 CM 指针，每张图都不同且与该图 ents 同一新
  hunk 区（例 killhouse 1C58=19E5191C/ents=19EC17D0，回到 firingrange
  1C58=1CB89684/ents=1CC2A910）。§12.70 “第三次加载碰撞未重载”在当前代码
  **已解决**，`CM not reloaded` 守卫保留作兜底。加日志后全量回归 **29/29 通过**
  （`build/regress_cmpost.log`）。
- **arg1（level+0x1c）为空的原因**：与本文件 §12 早先记录一致——宿主路径上
  `0x456510` 只写 level+0xac / +0x6c，从不写 +0x1c。CM_LoadMap 主查找因此
  落空，稳定走 arg0 回退（0x662E41–0x662E58），且回退路径已覆盖全部回归与
  4 图轮换。**结论：不修**。若将来要走主路径，可在 `ol_cm_wrap` 里把
  `g_cm_name` 同时写入 arg1，但这会换到 0x662E1C 的另一条拷贝路径，必须先
  隔离实测再跑全量回归。

---

## 13. 未闭合事项清单（2026-12-08 建立，按优先级）

| # | 事项 | 现状 | 下一步 |
|---|---|---|---|
| 1 | 网络层 UDP 28960 / 真实客户端接入 | 未实现（主线） | 用户已同意在 P0/P1/P3 后解冻实施 |
| 2 | 长轮换耐久 | **通过**（`build/soak_rot24.*`，`OL_SV_REMAP_REPEAT=24`）：24/24 switching + SV_Map returned + zone released，360 s 存活，live step=10752，无 Com_Error/超限/回退/halt，CM 指针每图更新 | 可选：加入回归（耗时 6 分钟，建议仅 `-Soak` 开关） |
| 2a | 每次换图 1 次 VEH 恢复的 AV `0x49CAF0` | 线性：rot4 ×4、soak ×24；栈 0x49CFB9←0x49D3C5←0x456821←0x617001（SV_Map 内 0x456510 客户端段的 DB 查找）。另有一次性 `0xC53388`（首载，所有日志都有）与 `0x75DF7C`（首次 shutdown） | **已修（12-08）**：源头是 `0x45681C call 0x49D3B0(0x10,name)`，返回值不用（同 0x456844 fx_map）。默认 NOP，`OL_KEEP_COMWORLD` 恢复。`build/nopcw_rot4.*`：0x49CAF0 ×4→×0，remap 标记不变。全量回归见 `build/regress_cwdef.log` |
| 3 | 大地图导航回归缺口 | `live_nav_bots` 只测 firingrange | 增加 highrise（IIPS）场景 |
| 4 | GSC 执行 | 仅静态 VM 映射（§12.67） | 恢复 builtin 注册表（id→C 函数） |
| 5 | CM_LoadMap 主查找（arg1=level+0x1c） | 恒为空，走回退；不修（§12.71） | 仅在有收益时隔离实验 |
| 6 | 版本管理 | 目录非 git 仓库，本机无 git | 用 `build/snapshots/<ts>_*` 留底；用户决定是否建库 |
