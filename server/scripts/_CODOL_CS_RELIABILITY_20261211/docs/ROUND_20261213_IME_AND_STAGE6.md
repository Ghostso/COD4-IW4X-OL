# 2026-12-13 轮次记录：输入法/Sogou 崩溃消除 + stage 6 新卡点

> 单次拉起：`run_codol_001\runs\ONCE_20261213_022921`（02:29:13 起，02:31:28 结束）
> 实验脚本：`_tmp_ime_switch\run_ime_experiment.ps1`（本次 `-NoDedi`）
> 结论：**Sogou 崩溃已消除**；客户端首次到达 **stage 6（entered world）**；
> 新卡点是 **mp_village/war 的 gamestate/checksum**，仍在 0x648E1 路径退出。

---

## 1. 本次实验条件

| 项 | 值 |
|---|---|
| 默认输入语言 | 运行前 `zh-Hans-CN,en-US` → 切换为 `en-US,zh-Hans-CN` → 跑完恢复 |
| 输入法看门狗 | `_tmp_ime_switch\ime_watch.py`：给游戏窗口/子窗口发 `WM_INPUTLANGCHANGEREQUEST`，对 UI 线程 `ActivateKeyboardLayout(0x04090409)`，每秒记录 Sogou/PicFace 模块 |
| 提权代理 | `CODOLServer\_mainline\elevated_agent.py`（经 UAC 启动，pid 15828，`debug_privilege=true`） |
| 启动链 | `launch_engine_chain.ps1 -Seconds 600 -NoDedi`（C# 独占 28960，`--no-battle`） |
| 崩溃转储 | 已配 WER LocalDumps：`HKLM\...\LocalDumps\codoMP_client_shipRetail.exe` → `C:\ProgramData\CODOLWER`，`DumpType=2`（full），`DumpCount=4`（本次崩溃发生在配置之前，故本次没有 dump） |

**离线先验证**：32 位 GUI 探针（聚焦 TextBox）在 en-US 默认下只加载
`IMM32/MSCTF/textinputframework`，**0 个 Sogou 模块**，线程 HKL=0x04090409。
→ 说明“默认语言切 en-US”确实能阻止 Windows TSF 把搜狗 DLL 装进新进程。

---

## 2. 为什么之前会崩在搜狗（结论）

不是游戏“使用”搜狗，而是：

1. 搜狗是系统默认中文输入法，Windows TSF/IMM32 会把
   `SogouPY.ime`、`SogouTSF.ime`、`PicFace.dll`、`Resource.dll` 加载进任何创建输入上下文的进程。
2. 两次旧 dump 的异常线程都是 **0x760**，异常 PC 在搜狗代码里：
   - `GbDump.1`：`PicFace.dll+0xF66CC`
   - `GbDump.2`：`SogouPY.ime+0x25AFAC`
   - 两条都是同一条指令 `8B 4E 3C` = `mov ecx,[esi+0x3C]`，`ESI=0`，异常参数 `[0x0,0x3C]`。
3. 原始调用栈（去掉异常分发帧）：
   `ntdll 线程启动 → KERNELBASE → GbSpy.dll+0x1839 → PicFace/SogouPY → 崩溃`。
   `GbSpy.dll` = 腾讯随游戏带的 **GameBaby TQMCenter 1.0.12.2934**；
   `GbDump.*` 就是它写的。`GbSpy+0x1836` 是 `call [ctx+0x10]`（回调指针），
   这次 call 落进了搜狗代码。
4. 所以 `+set ui_scaleform_ime 0` 没用：它只关游戏 Scaleform 自己的 IME 集成，
   不阻止 Windows/CEF 加载搜狗，也不阻止 GbSpy 的回调。

本次运行中看门狗全程未记录到任何 Sogou 模块 → **该崩溃不再发生**。

---

## 3. 本次实际时间线（新卡点）

| 时间 | 事件 |
|---|---|
| 02:29:32 | 客户端 pid 13864 启动；看门狗记录窗口 `使命召唤online` / `MSCTFIME UI` / `Default IME`，**无 Sogou** |
| 02:30:54 | 客户端 `11/4 RoomInfoBag` 选图：**`mp_village` / `war`**（req=1 max=12 diff=0）→ lobby 更新 active_room |
| 02:31:04 | C# 收到 NAT 29B（peer 127.0.0.1:22011）；lobby 推 StartGame |
| 02:31:05 | C# KX：`securityKey` 更新为 `438beb3981ababfad99287fb3d00b8db`（source=key_file）；描述符原子重导出，`key_source=key_file`、`key_sha256=42fa1e71...` |
| 02:31:07 | OOB `connect`；C# 发 gamestate：`房间图=mp_village gt=war`，`checksum 文件缺失 -> 0xFFB56D7E`，228B |
| 02:31:21-23 | 客户端 gamestateupdate stage 1→6 |
| 02:31:23.166 | **`Client entered world (stage 6)`** |
| 02:31:23.359 | 客户端发 1 条 usercmd（ack=85，bodyLen=33） |
| 02:31:23.393/449/495 | 客户端连续 3 次 `cancelConnect` |
| 02:31:25 | 进程退出，`rc=0xFFFFFFFF`（run_all t=110.0） |
| 02:31:24 | `BugTrace.log` 更新；栈 RVA `0x14D0BA`、`0x261A56` |
| 02:31:25 | `tqm\dump` 目录 mtime 更新但**没有落盘 dump**（GbSpy 写入失败/被 ACE 挡） |

`0x14D0BA` / `0x261A56` 正是已知 **`exe+0x648E1`（CM_LoadMap / configStringChecksum / CG）**
崩溃栈里的 `0x54D0BA` / `0x661A56`。即：搜狗线程没了，客户端改在**地图加载/configstring 校验**
路径上退出。

### 触发条件（高置信）

- 客户端选的是 **mp_village / war**，不是已验证的靶场；
- C# 的 gamestate 是**靶场 fixture** 只改 mapname/gametype 适配成 mp_village/war；
- 本次 `-NoDedi`，没有引擎宿主为 mp_village 算 `configStringChecksum`，C# 回退 `0xFFB56D7E`；
- 客户端加载完世界后做 configstring/地图校验 → 失败 → cancel → 在 0x648E1 路径退出。

---

## 4. 本次顺带验证的 P0（会话身份单一真源）

运行期日志确认：

```
[02:31:05.467] KEY securityKey(16B) 已按会话键文件更新 = 43 8b eb 39 ... source=key_file sha256=42fa1e71...
[02:31:05.489] SESSION 权威会话描述符已导出 ... key_source=key_file key_sha256=42fa1e71...
```

运行后描述符：

- `battle_security_key.txt` = `438BEB3981ABABFAD99287FB3D00B8DB`
- `session_descriptor.json` 的 `key_source=key_file`、`key_sha256=42fa1e71...`
- `session_record.bin` 255B，key 在偏移 150（地图名长度决定，不能写死 0x99）

→ **descriptor 跟随 KX key** 这条链路真实生效；三份 key 互相不一致的问题已在服务端侧收敛。

---

## 5. 今天已改的代码（P0 批次，离线验收 578/0）

C#（`_CODOL_CS_RELIABILITY_20261211`）：

- `src/Engine/ServerConfig.cs`：新增 `ResolveSessionIdentity`（key_file → 最新 run kit → config → 16×01，带 source/sha/generation）；`LiveSecurityKey` 改为其包装；新增 `legacy_key_resolution` / `session_descriptor_strict`；`session_map` 空/auto 支持。
- `src/Engine/SessionExporter.cs`：`ExportWithKey`；temp+`File.Replace` 原子写；JSON 增加 `key_source/key_sha256/key_generation/key_file`。
- `src/Engine/ClientLogic.cs`：KX 解析到本局键后按 sha 原子重导出描述符。
- `src/Engine/ServerHost.cs`：启动用 bootstrap 导出；`session_map=auto` 跟随 active_room。
- `config/combat_server.cfg`：`session_map=mp_firingrange`、`require_session_map_match=1`、`session_currentplayers=0`。
- `src/Program.cs`：`--export-session` 走解析器并打印来源。

Kit（`_KIT_SNAPFIX_20261211`）：

- `lobby_server.py`：key fail-open 到 16×00 占位（文件存在但非法才退出）；修复**从未 import io** 导致文件分支失效的潜伏 bug；读桌面描述符 endpoint 并校验三个 bin 的 SHA；67B 空槽零填充；mmbook 92B 只记录（`CODOL_BOOKING_STRICT=1` 才拒绝）；所有 active_room 写入都 `_mirror_room`。
- `codol_crypto.py`：67B/24B 地址块参数化 host/port，不再写死 127.0.0.1:28960。
- `_run_once_hashes.json` 已重新生成。

工具：

- `_tmp_ime_switch\ime_state.ps1`（save/en/restore 默认输入语言）
- `_tmp_ime_switch\ime_watch.py`（窗口/线程切 en-US + Sogou 模块监测）
- `_tmp_ime_switch\run_ime_experiment.ps1`（清理→看门狗→单次拉起→恢复→汇总；新增 `-Dedi` 开关与 WER dump 收集）
- `_tmp_snapcheck_20261212\dump_full.py` / `dump_unwind.py`（模块/异常/EBP 链解析）
- `_tmp_snapcheck_20261212\crash_chain*.py`（GbSpy/PicFace/SogouPY 导入导出与反汇编）

---

## 6. 明天计划（按优先级）

### P1（先做，一次拉起）验证 checksum 是不是致命点

**动作**：跑 `run_ime_experiment.ps1 -Seconds 600 -Dedi`（不加 `-NoDedi`），让 dedi 为
`mp_village/war` 算真实 `configStringChecksum` 写入 `config/cs_checksum.txt`；
WER LocalDumps 已就绪，若再崩会留下 full dump。

**验收**：
- C# 日志出现 `引擎宿主 checksum 文件缺失` **消失**，改为 `引擎宿主自算: config/cs_checksum.txt`；
- 客户端 stage 6 后保持连接 > 30s、不再 `cancelConnect`；
- 若仍崩：`C:\ProgramData\CODOLWER\*.dmp` 出现完整 dump，用 `dump_unwind.py` 解析出异常地址/模块。

**风险**：dedi 加载 mp_village 可能晚于客户端校验点（C# 每 2s 重发 gamestate，可能赶上 stage 6）；
若来不及，需要 C# 在 `cs_checksum.txt` 出现前延迟 gamestate 或延迟 StartGame。

### P2（离线，去 dedi 的长期解）C# 自算 NCS checksum

- 依据：`ONCE_20261213_022921\kit\ncs_groups.json`（本次抓到 125 个组对象）+ 客户端
  0x7BC570 / 0x662870 / 0x661A30 的 CRC32 continuation 算法。
- 新建 `src/Codol/NcsBank.cs`：seed=按注册顺序对表名 CRC32；checksum=按槽位顺序对值 CRC32；
  删除 `0xFFB56D7E` 静默回退；SelfTest 加 KAT（`CRC32("123456789")=0xCBF43926`）。
- 完成后服务端不再依赖 dedi 的 checksum 文件。

### P3（地图/gamestate 本体）mp_village/war profile

- 当前 cs0/gamestate 仍是 3.19 靶场 fixture；mp_village/war 只改了 mapname/gametype。
- 需要按 `ncs_groups.json` / 客户端 zone 生成对应 configstring 池；或先取得一张真实
  mp_village/war gamestate 样本。
- 同时做 P2-8 deferred configstring（159ms hold/127B drain）与 P2-9 matchdata 尾，
  避免“gamestate 被旧可靠命令覆盖”。

### P4（启动链固化）

- 把“默认输入语言切 en-US + 看门狗”固化进 `run_all.py` 或 `launch_engine_chain.ps1`
  （当前是外部 wrapper）；跑完自动恢复。
- 确认 `taskkill /F /IM` 清理不再误杀其它实例（改用 Job/精确 pid）。

### P5（诊断）

- 保留 WER LocalDumps 直到 0x648E1 有完整 dump；拿到后按异常模块/偏移定位。
- 若确认是客户端 flake，再评估是否加一次自动重试；**不要用重试掩盖确定性失败**。

---

## 7. 明天开局命令（复制即用）

```powershell
# 1) 提权代理（会弹 UAC，点“是”）
Start-Process python.exe -Verb RunAs -ArgumentList @('-X','utf8','-u',
  'D:\BaiduNetdiskDownload\使命召唤OL\CODOLServer\_mainline\elevated_agent.py')
python -X utf8 D:\BaiduNetdiskDownload\使命召唤OL\CODOLServer\_mainline\agent_client.py ping

# 2) 单次拉起：en-US + 看门狗 + dedi（P1 实验）
powershell -NoProfile -ExecutionPolicy Bypass -File `
  D:\BaiduNetdiskDownload\使命召唤OL\_tmp_ime_switch\run_ime_experiment.ps1 -Seconds 600 -Dedi

# 3) 看结果
#    _tmp_ime_switch\summary_<stamp>.txt
#    C:\ProgramData\CODOLWER\*.dmp（若有）
```

跑完 `run_ime_experiment.ps1` 会自动恢复输入语言；提权代理需要手动结束（或留着下次用）。

---

## 8. 环境副作用与回滚

- 输入语言：已恢复为 `zh-Hans-CN,en-US`（原状态在 `_tmp_ime_switch\ime_state.json`）。
- WER LocalDumps：保留（对下次诊断有用）。删除：
  `reg delete "HKLM\SOFTWARE\Microsoft\Windows\Windows Error Reporting\LocalDumps\codoMP_client_shipRetail.exe" /f`
  （需管理员）。
- 提权代理：pid 15828 仍在运行（localhost + token）。不需要时 `taskkill /PID 15828 /F`。
- 单次拉起令牌：本次已消耗；下次 `launch_engine_chain.ps1` 会重新 `--authorize-next-launch`。

---

## 9. P1（15:30 单次拉起）+ 端砚（inkstone）结果

- run：`ONCE_20261213_153030`；客户端选 **mp_strike_sh/war**。
- dedi 已启动并加载该图；`scan_mp_strike_sh.out` 第 541 行：
  `[svdrive] configStringChecksum=0x9EAF0C86 seed=0x2ED8BF1B groups=27 stable=1 tries=9`
  但 **没有写 `config/cs_checksum.txt`**（dedi 只算/打印，没有落盘；C# 仍收到“文件缺失”）。
- 客户端 NCS 采样（`chain.txt`）：
  - t=64–84s：`[0x77D8240]=0xFFB56D7E`（前端值）
  - t=104s：`[0x77D8240]=0xA588D698`（125 组，地图加载后的门控值）
  - t=108s：stage 6；t=109s：cancelConnect；t=110s：退出
- 三方值不一致：C# 下发 `0xFFB56D7E`、dedi 算出 `0x9EAF0C86`（27 组）、客户端门控 `0xA588D698`（125 组）。
  **checksum 不匹配是 stage 6 后 cancel 的最强候选**。
- 端砚（inkstone skill）批量结果：
  - `ncs_groups.json` 的 125 项是**两段 dump 拼接**（0–32 与 55–87 逐字段重复），唯一组约 59；
    顺序是 `sortkey` 分层（0 base/marketplace → 1 gametype → 3 level → 4 void），索引号不是注册顺序；
  - 用捕获的 `ncs_codinfovalue_dvar` 165 条按朴素 CRC32 复算 **未命中** 采样器的 `0x16D83577`，
    说明 fold 的字符串/槽位顺序或编码还未闭合，C# NcsBank 需要继续反汇编 0x661850/0x661A30。
- 下一步（离线可做，下一次单次拉起验证）：
  1. 让 nt10 的 NCS 采样器把 `[0x77D8240]` 的非零值实时写到 run kit 的 `client_checksum.txt`；
  2. C# 每次 gamestate TX 前读该文件（`cs_checksum_file` 指向它），把客户端自己的门控值原样回发；
  3. 用 `-NoDedi` 跑一次，验证 stage 6 后是否还 cancel；若不再 cancel，checksum 就是致命点，
     再回头把 fold 算法做成 C# NcsBank（不再依赖客户端采样）。

---

## 10. 已落地（离线验证）：客户端 checksum 回发

按端砚（inkstone）的 `echo_patch_spec` 实现，代码已改、未拉起：

**nt10（kit 副本）**
- 新增 `_write_client_checksum(path, value, logf)`：单行 ASCII `0x%08X\n`，tmp + `os.replace` 原子替换；值为 0 拒写；失败只记日志。
- `ncsgroup_thread` 的 0.25s 轮询里每 tick 读 `[0x77D8240]`，非 0 且变化时写
  `<run kit>\client_checksum.txt`；启动/退出各打一条 `-- [CK] target=... / exit ...`。
- 只改 kit 副本；`nt10.py` py_compile 通过；`_run_once_hashes.json` 已重新生成。

**C#（`_CODOL_CS_RELIABILITY_20261211`）**
- `ServerConfig` 新增：`client_checksum_file`（空=自动发现）、`use_client_checksum_echo`（默认 false，config 置 1）、`wait_client_checksum_ms`（默认 0）。
- `GameStateAdapt.TryReadChecksum` 候选顺序：`env CODOL_CLIENT_CHECKSUM` → `client_checksum_file` →
  `..\run_codol_001\runs\ONCE_*\kit\client_checksum.txt`（mtime 最新）→ legacy `cs_checksum_file`。
  读端 `FileShare.ReadWrite|Delete`，Trim/BOM/裸 hex 宽容，**0 视为无效**；失败仍回退 `0xFFB56D7E`。
- `ForRoom` 日志改为 `configStringChecksum=0x… (来源: <绝对路径>)`，便于逐 TX 对账。
- `config/combat_server.cfg` 已加 `client_checksum_file =`、`use_client_checksum_echo = 1`、`wait_client_checksum_ms = 0`。
- 构建 `BUILD OK`；自测 **582/0 全绿**（新增 4 项：显式路径/0 无效/缺失/自动发现）。

**下一次单次拉起（待授权，`-NoDedi`）验收**
- nt10 日志出现 `-- [CK] wrote 0x%08X`，文件内容与之一致；
- C# 日志 `GAMESTATE configStringChecksum=... (来源: ...client_checksum.txt)`，不再出现 `引擎宿主 checksum 文件缺失`；
- 客户端 stage 6 后不再 3×`cancelConnect`、连接保持 >30s；
- 若仍有 1 次 fallback：把 `wait_client_checksum_ms = 300` 打开再试（有界等待，不无界阻塞）。

**兜底/后续**：端砚的 `ncs_fold_mismatch` 清单指出 101 vs 125 组、strings 截断、fold 增量顺序、
seed 出处等；下一步先抓 `ncs_fold.txt` 并用中间值 `0xFFB56D7E` 定标，再把 fold 做成 C# NcsBank。

---

## 11. 2026-12-13 用户指令：不要再动输入法

- 以后**不修改系统默认输入语言**：不跑 `ime_state.ps1 -Action en/restore`，不自动切 en-US。
- `run_ime_experiment.ps1` 新增 `-NoImeSwitch`：
  - 跳过输入法状态检查；
  - 不启动 `ime_watch.py`（不向游戏窗口/线程发 `WM_INPUTLANGCHANGEREQUEST` / `ActivateKeyboardLayout`）；
  - 结束时不做 restore。
- 下一次单次拉起命令因此改为：
  `run_ime_experiment.ps1 -Seconds 600 -NoImeSwitch`（默认 `-NoDedi`）。
- 代价：如果当时的默认输入法仍是中文/搜狗，Sogou/GbSpy 崩溃可能在 stage 6 前复现，
  checksum 回发实验可能到不了门控点。**不再用改全局输入法来规避**；只能由用户自行设置，
  或经用户明确同意后采用进程内方案（`ImmDisableIME` 等）。

---

## 12. 2026-12-13 16:09 单次拉起（-NoImeSwitch，checksum 回发）

- run `ONCE_20261213_160941`；客户端 16:11:04.579 到 **stage 6**，发 1 条 usercmd，
  16:11:05.943 起 3×`cancelConnect`，16:11:05 进程退出。
- 新 dump（16:11:05）**又是 Sogou/GbSpy**：
  `SogouPY.ime+0x25AFAC` 与 `PicFace.dll+0xF66CC`，同一 `mov ecx,[esi+0x3C]`；
  调用链 `GbSpy.dll+0x1839 → PicFace/SogouPY`。因为本次 `-NoImeSwitch`，没有切 en-US。
- **checksum 回发机制本身已工作**：`kit\client_checksum.txt` 在 16:11:03 写成 `0x31B6329A`；
  C# 日志 `configStringChecksum=0xFFB56D7E (来源: ...\kit\client_checksum.txt)` ——
  来源正确，但 C# 在 16:11:03.411 那次 TX 读到的还是**旧值**（采样器写入晚于该 TX），
  下一次 TX 在 stage 6 之后，客户端门控仍用 `0xFFB56D7E`。
- 结论：现在有两个独立问题：
  1. **Sogou/GbSpy**：不改输入法就必现；本次 stage 6 后 ~0.5s 被它打死。
  2. **checksum 时序**：读到 `client_checksum.txt` 变化后要**立即补发一帧 gamestate**，
     不能等 2s 定时（否则最后一帧在 stage 6 之后）。
- 约束：用户明确“不要再动输入法”，所以 Sogou 只能由用户手动设置输入法，
  或经用户明确同意采用进程内方案（`ImmDisableIME`/加载拦截，需要注入）。

---

## 13. 为什么“之前从未有过”这个 Sogou 崩溃

查 2026-12-12 18:41 那次被当作“成功”的 run（`ONCE_20261212_184132`）的 `chain.txt`：

```
[state] t=113.3s clientState = 3
[state] t=116.3s clientState = 6
[state] t=125.3s clientState = 7
[state] t=126.6s clientState = 8
[state] t=127.1s clientState = 9
[state] t=591.7s clientState = 0
```

- 它**从未到过 state 10**，在 state 9（CA_PRIMED）停了 **465 秒**，然后回到 0。
  “t≈113 连上 28960 并一直活到结束”实际是**停在 state 9**，不是进了世界。
- 同一份 `chain.txt` 在 t=16.6s 已有 Sogou 的 file mapping：
  `Local\SGPY_sgim_urlGuide_bin15.7.0.2109...`、`SogouPY.users\...\sgim_del_word.bin`
  ⇒ **Sogou 当时就已经加载/活动**，不是今天才出现。
- 第一次到 state 10 是 2026-12-13 00:48（快照体修好之后），也就是第一次出现 Sogou dump；
  今天到 stage 6 后同样崩。

**结论**：Sogou/GbSpy 崩溃是**潜伏的环境问题**，触发点是客户端进入 state 10 之后的
设置/等待/世界加载 UI（GbSpy 的监视线程 `call [ctx+0x10]` 落进 PicFace/SogouPY）。
之前的 run 卡在 state 9，永远到不了那一屏，所以“从未有过”。
它不是 P0 key/descriptor、checksum 回发或输入法改动引入的回归；
相反，是我们把客户端第一次推过了 state 9，才把它暴露出来。

---

## 14. 反例：2026-11-14 真进过游戏、Sogou 在进程里也没崩

`run_codol_001\runs\ONCE_20261114_022021`（`_launch_cmdtime.log` + `kit\_battle_out.txt`）：

- 用的是 **legacy battle_server.py / codol_battle_server.exe**，不是当前纯 C#；
- active_room = **mp_cargoship / coop**（source=`room_map.txt`，强制图）；
- 客户端 t=10.5s 已加载 Sogou（`Local\SGPY_sgim_*`、`SogouPY.users\...`）；
- t=74.2s **clientState = 10**；gamestate 也是 `csChecksum 0x62F0CDCD -> 0xFFB56D7E`；
- 客户端走完 stage 1→6，**没有 cancelConnect**，随后收到 7000+ 条 `TX_SNAPSHOT`
  （85B，`mirror=6851/306`，位置在动），直到 t=192 才退出 rc=1。

**结论修正**：
- `0xFFB56D7E` 这个 checksum 回退**本身不致命**；旧路径同样用它，客户端照样进。
- Sogou 在旧路径也在进程里，但**没有崩**。
- 当前 C# run 的差异是：客户端选的是 **war / mp_strike_sh（或 mp_village）**，
  C# 用靶场 fixture 只改 mapname/gametype 适配成 war；客户端 stage 6 后
  **3×cancelConnect**，Sogou/GbSpy 崩溃发生在这个 cancel/错误 UI 之后。
- 旧路径强制 **mp_cargoship / coop**（room_map.txt），gamestate 与客户端加载的图/模式一致，
  所以没有 cancel，也就没有 Sogou 崩溃。

⇒ 真正要修的是 **war/mp_strike_sh 的 gamestate/模式适配**（或先强制回已知可用的
mp_cargoship/coop / mp_firingrange/coop 做 A/B），不是输入法。
下一步 A/B（不改输入法）：用当前 C# + 强制 mp_cargoship/coop（恢复 room_map.txt 覆盖），
看是否还会 cancel/Sogou 崩溃；若不再崩，就把 P3 的 mp_village/war gamestate 做对。

---

## 15. A/B 强制地图开关（已离线实现，默认关闭）

目的：复现 2026-11-14 的旧成功条件（**mp_cargoship / coop**），用当前 C# 验证
stage 6 后的 cancel 是否消失；不改输入法。

**实现**
- `_KIT_SNAPFIX_20261211\force_map.txt` = `mp_cargoship/coop`（一行；`off`/空=关闭）。
- `lobby_server.py` 新增 `_resolve_forced_map()`：`CODOL_FORCE_MAP` 环境变量 >
  `CODOL_FORCE_MAP_FILE` > `force_map.txt` > `room_map.txt`；单 token 默认
  `mp_cargoship/coop_*` → coop，其余 tdm。
- 生效点（三处，全部默认关闭）：
  1. 21/5 findSessions 的 mission session 对象：强制 map/gt，`_is_fr=False`，max=1；
     走普通 mission 对象（0x1000003），不再套靶场 0x1000007；
  2. 11/4 `write_active_room_explicit`：覆盖 RoomInfoBag 的 map/gt，max=1/req=1/mode=gt；
  3. 11/13 `write_active_room` 与 `session_objects(qk)`：同样用强制值。
- `run_frozen_chain_once.py` 的 CORE 已加 `force_map.txt`；manifest 已重生成；
  `lobby_server.py` py_compile 通过；`_resolve_forced_map()` 实测返回
  `('mp_cargoship','coop', ...force_map.txt)`。
- C# 侧无需改代码：active_room=mp_cargoship/coop/max=1 会让 `ForRoom` 合成
  cs0 `2482=2 / 2485=1`（旧成功值）；`cs_weapons_enable=off` 已无 extras。

**下一次 A/B 命令（不改输入法）**
```
run_ime_experiment.ps1 -Seconds 600 -NoImeSwitch
```
（默认 `-NoDedi`；force_map.txt 会随 CORE 自动进 run kit。）

**验收**
- lobby 日志出现 `[FORCE_MAP] ... -> map=mp_cargoship gametype=coop max=1`（21/5 与 11/4 各一次）；
- active_room.json = mp_cargoship/coop/max_players=1；
- C# gamestate = `房间图=mp_cargoship gt=coop`，cs0 `2482=2 / 2485=1`；
- 客户端 stage 6 后**不再 3×cancelConnect**、无 Sogou dump、连接保持 >30s；
- 若仍 cancel：按端砚 A3（关 extras，已 off）/A4（2482/2485）/A5（回放旧 233B）继续。

**回滚**
- 把 `force_map.txt` 内容改为 `off`（或空）即可关闭，动态地图路径恢复；不要直接删除，
  否则 `_run_once_hashes.json` 需重生成。
- 代码侧改动集中在 `lobby_server.py` 的 `_resolve_forced_map` + 三处调用，默认关闭时行为不变。

---

## 16. 端砚模型要求 + Deepseek 复核结果（2026-12-13）

- CLI 的 modelRef **大小写敏感**：必须 `--model Deepseek-v4.1-Flash-1017` 或 `--model GLM-5.3`；
  小写 `deepseek-v4.1-flash-1017` / `glm-5.3` 会报 `HEADLESS_MODEL_NOT_FOUND`。
  默认小模型只有 1B，不可用（用户明确要求）。
- 用 `Deepseek-v4.1-Flash-1017 --work-mode research` 重跑 A/B 分析（135.4s / 34.4s），
  比默认模型多出的关键点：
  - 旧 233B body 的 NUL 分隔块共 **9 段**（map / gametype / cs0 / 空块 / cod / 1 /
    'e0 0 0 1' / '1159' / '0'），其后是 **42B 二进制尾**：
    `CC5B9200 9888A66C C6A42262 1AB9A5C5 220012D1 94CD3472 4B6B2800 2222A691 05 00×8 05`；
  - 旧包 `0x03` 在 body idx5（`00 00 00 00 00 03 00 00 00`），而 C# `Adapt` 用 `a[4]==3`
    判定版本 —— 头布局可能差 1B，当前 232B 与旧 233B 不是同构；
  - 旧 cs0 130 字节（NUL 于 body[165]），`2482=2 / 2485=1`；当前 war 预计 `2482=0 / 2485=12`；
  - 旧路径 cs0 之后**没有** 159..245 武器组；当前 `cs_weapons_enable=off` 已避免；
  - 主嫌疑排序：gametype=war（playlist 无）→ checksum 值属于另一组 map/gt → map/BSP →
    2482/2485 → 尾部 42B/0x05 终止结构。
- 结论：A/B 除了 map/gt，还应做 **A5：直接回放旧 233B TX_GAMESTATE**，这是最能区分
  “gametype 语义”与“字节结构/尾部”的单变量实验。

---

## 17. A2（强制 mp_cargoship/coop）BSP 报错定位（2026-12-13 17:03）

- run `ONCE_20261213_170357`；lobby 日志确认强制生效：
  `[FORCE_MAP] ... -> map=mp_cargoship gametype=coop max=1`（21/5 与 11/4 各一次），
  最终 `active_room.json = mp_cargoship/coop/max=1`。
- C# 也正确：`游戏状态适配: 房间图=mp_cargoship (BSP=mp_cargoship) gt=coop req=1 max=1
  (259B -> 233B)`，与旧成功包同为 233B；checksum 仍 0xFFB56D7E。
- **但客户端在 t≈73s 报 `WIN_MAPBSP_ERROR`，调试串 `mapname='coop'`**，
  随后 clientState 回 0、cancelConnect 刷屏；此时 C# gamestate 还没到（17:05:21 才 TX），
  所以 BSP 错发生在**房间/session 选图阶段**，不是 C# gamestate。
- 客户端 11/4 RoomInfoBag 仍是 `mp_arkaden_sh / war`（每次 run 客户端自选图都不同）；
  服务端强制只改了 active_room/21/5 对象，没有让客户端把 `preloadmap` 变成 `mp_cargoship`。
- 最可疑点：forced 分支把 21/5 mission 对象改成了 **非靶场** 形态
  `build_mission_session_object(False, game_type_override=None -> 0x1000003, address67=True)`；
  旧成功路径用的是**靶场形态** `True / 0x1000007 / 67B`。客户端把该对象的 map 字段读成了
  gametype `coop`，于是去找 `coop.bsp` → WIN_MAPBSP_ERROR。
- 结论：A2 证明“只强制服务端 active_room/gamestate”不够；要么保持旧成功对象的形态
  （`True/0x1000007`，只换 map_override），要么在 11/4 RoomInfo 推送里把客户端
  `preloadmap` 真正改成 mp_cargoship。A5（回放旧 233B）在 BSP 阶段不会生效，
  因为它发生在 gamestate 之前。

---

## 18. 动态地图纠正：撤销一切指定/回退（2026-12-13 17:18）

用户指出“动态地图不得指定地图”后，已撤销 A2 的强制路径，并把“隐式回退”也一并拆掉：

| 位置 | 旧行为 | 现行为 |
|---|---|---|
| `_KIT_SNAPFIX_20261211/force_map.txt` | 存在则强制 map/gt | **已删除** |
| `run_frozen_chain_once.py` CORE | 拷贝 `room_map.txt` | **已移除**；地图唯一来源=客户端 |
| `lobby_server.py::_resolve_forced_map` | force_map 缺失时回退读 `room_map.txt` | **不再读 room_map.txt**；只认显式 `force_map`/env（A/B 用） |
| `ServerHost.Initialize` | `session_map` 空且无 `active_room` → 回退 `Config.MapName`（mp_firingrange） | **不回退**：等待客户端选图，启动阶段不导出描述符 |
| `GameStateAdapt.ForRoom` | 无 `active_room` 时原样发 fixture | auto 下返回 **null**，调用方暂缓下发（不回落固定图） |
| `ClientLogic.PumpGameState` | 无图也照发 | `ForRoom==null` 时记录一次 WARN 并等待，不递增/不发送 |
| `active_room` 选择 | 取最新文件（可能是上一局） | 只接受 **10 分钟内**的 `active_room.json`，防残留地图冒充本局 |
| `ClientLogic` KX | 只在 key 变化时重导出 | KX 时重新解析 `active_room`；key 或地图变化都原子重导出 |
| `Program --export-session` | 不解析 auto 地图 | 先解析 `active_room`，无图则退出码 3 + 明确原因 |
| `combat_server.cfg` | `session_map = mp_firingrange` | `session_map =`（auto），`require_session_map_match = 0` |

另外：`map = mp_firingrange` **只是本服世界/物理基座资产**，不是会话地图；会话地图/gamestate
一律跟随客户端 `11/4 RoomInfoBag -> active_room.json`。`GameWorld.TrySwitchMap` 有对应 clipmap
才切世界，没有就保持基座，不影响客户端加载自己选的地图。

**离线验证（未拉起游戏）**：
- 临时配置把 `gamestate_room_dir` 指向空目录 → `--export-session` 退出码 3，
  报“会话地图未解析…禁止回退固定图”；
- 临时放入 `mp_nightshift_sh/war` 的 `active_room.json` → 导出成功，
  `session_descriptor.json` 的 `session_map = mp_nightshift_sh`，record=257B；
- `--selftest` **584/0 全绿**（新增 2 项：无 active_room 时禁止回退固定图；无房间时 gamestate 不回落 fixture）。

**证据修正**：`war` **是真实 gametype**（`COD OL/Ayria/.../mp_playlists_shipRetail_release.info:169`
有 `script war`），此前“playlist 里没有 war”的说法仅针对某份旧 playlist，不应再当作结论。
因此“war 无效”不作为下一步假设；动态路径应让 gamestate/session 忠实携带客户端给的 `war`。

---

## 19. 用户定案：协议由 C# 引擎服原生承载（2026-12-13 20:55）

用户明确纠正：“不是让你把协议写到引擎服里了吗”——这里的“引擎服”指
**C# `CODOLCombatServer.exe`**（计划文档里的“C# 引擎服”），不是 `codol_dedi` 宿主。
上一轮我把运行时临时改成“C# 协议服 + 默认 dedi”，方向错了，已撤回：

| 文件 | 现状态 |
|---|---|
| `_tmp_ime_switch/run_ime_experiment.ps1` | 恢复 `-Dedi` 可选；**默认不拉 dedi**，C# 引擎服单独承载 28960/协议 |
| `config/combat_server.cfg` | `use_client_checksum_echo = 1`、`wait_client_checksum_ms = 0`：回到 C# 原生协议路径 |
| `launch_engine_chain.ps1` | 保留 `build/dedi_status.txt` 诊断（只在显式 `-Dedi` 时有用） |
| `src/Engine/GameStateAdapt.cs` | `TryReadChecksum` 的等待逻辑保留，但默认路径仍是客户端回声/legacy，不依赖 dedi |

结论：**C# 引擎服是协议与权威玩法的运行时**；`dedi` 只作为可选的引擎权威/校验宿主，
不是进对局的前置条件。用户另给的备选是“IW4X 形式”，当前先不做，先把 C# 引擎服进对局修通。

C# selftest **584/0**；本轮未拉起。下一次单次拉起需授权，使用 `-NoImeSwitch`、
默认不加 `-Dedi`、不设任何强制地图。
