// CODOL Combat Server v0.1 -- 服务端配置（独立实现）
//
// 形态参考 CoD4x_Server 的 dvar 风格「key = value」配置 + 命令行覆盖，
// 但字段名与语义是本版自定的 CODOL 战斗服配置，不复制其 cvar 表。
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Codol.Combat.Net;

namespace Codol.Combat.Engine
{
    public sealed class ServerConfig
    {
        // ---- 网络 ----
        public string BindAddress = "127.0.0.1";
        public int Port = 28960;
        /// <summary>netchan XOR 基础 challenge。当前 OOB challengeResponse 固定 1。</summary>
        public byte NetchanChallenge = 1;

        // ---- tick / 快照 ----
        /// <summary>权威帧率（Hz）。参考实现默认 128（用户指定的采样率）。</summary>
        public double TickHz = 128.0;
        /// <summary>快照下发频率（Hz）。默认与 TickHz 相同。</summary>
        public double SnapshotHz = 128.0;
        /// <summary>单帧最大步长（秒），防止长暂停后一次积分过远。</summary>
        public double MaxFrameTime = 0.25;
        // ---- [LEN-SCAN 2026-10-16] 快照体长度扫描实验 (纯实验开关, 默认关) ----
        /// <summary>固定追加到快照体尾部的字节数 (0=关)。</summary>
        public int SnapshotPadBytes = 0;
        /// <summary>长度扫描: >0 时每 25 帧把 pad 增加该值, 上限由 SnapshotPadMax 限制。</summary>
        public int SnapshotPadStep = 0;
        public int SnapshotPadMax = 400;
        /// <summary>扫描时每多少帧换一档。</summary>
        public int SnapshotPadEvery = 25;

        // ---- 战斗 ----
        public string MapName = "mp_firingrange";
        public string GameType = "coop";
        public int MaxClients = 1;
        /// <summary>握手未完成（尚未取得传输密钥/connect）的会话超时（毫秒）。超时后槽位立即回收。</summary>
        public double HandshakeTimeoutMs = 5000.0;
        /// <summary>已建立会话在无任何收包时的静默超时（毫秒）。超时后释放槽位与玩家实体。</summary>
        public double SessionTimeoutMs = 15000.0;
        /// <summary>重连状态策略：Off = 从不恢复（默认，因 xuid 属客户端自述）；Identity = 仅按 `\xuid\` 恢复。</summary>
        public ReconnectMode ReconnectPolicy = ReconnectMode.Off;
        /// <summary>重连状态保留窗口（毫秒）。超窗的记录不再用于恢复。</summary>
        public double ReconnectWindowMs = 30000.0;
        /// <summary>游戏状态（configstring）文件的路径；空字符串则使用内置最小 game state。</summary>
        public string GameStateFile = "config/firingrange-gamestate.bin";
        public int GameStateVersion = 0;
        public int GameStateField4 = 0;
        public int GameStateFieldC = 0;
        public int GameStateField8 = 0;
        /// <summary>[P0-VERIFIED-ENTRY 2026-10-16] 首帧快照使用严格对齐 0x471E90/0x671d80 5 段契约的基线帧，触发 client+0x3BE4=1 跃迁 CA_ACTIVE。</summary>
        public bool EnableVerifiedEntrySnapshot = true;   // [SETUPFIX-REVERT] 实测: true=完整快照(124B)能进世界; false=BuildCore(72B)卡"等待玩家数据"
        /// <summary>出生点 "x y z"；未设置时用参考实现的实测值。</summary>
        public double[] Spawn = new double[] { 48.0, -572.0, -116.0 };
        /// <summary>
        /// [2026-11-18] 出生点 Z 偏移量（正数抬高）。
        /// 实测：把 origin 放在地板顶面时，客户端渲染出来的人**半截埋在地板里** ——
        /// 说明客户端按"身体中心"解释 ps.origin，而我们的碰撞按"脚底"（mins[2]=0）。
        /// 玩家盒高 70（3.19 movement.c），半个身高 = 35，故默认用 35 抵消。
        /// </summary>
        public double SpawnZOffset = 35.0;
        public double WalkSpeed = 190.0;
        public double Gravity = 800.0;
        public double JumpVelocity = 270.0;
        /// <summary>水平移动模型。captured = 参考实现实录运动学（瞬时速度，默认）；
        /// smooth = v0.1 早期工程一阶逼近（含非实录常数 accel=10），仅实验用。</summary>
        public string MovementModel = "captured";
        /// <summary>竖直模拟（重力/跳跃）。off = 不模拟（实录参考实现从不改写 Z，默认）；
        /// on = 用 gravity/jump_velocity 积分（非实录常数，仅实验用）。</summary>
        public bool VerticalSim = false;
        /// <summary>[NO-POS 2026-10-17] true = 快照里完全不写 x/y/z/vx/vy，让客户端自己的预测物理（含重力/碰撞/正确 yaw）接管移动与落地。</summary>
        public bool OmitMotionAlways = false;
        /// <summary>[DIR-YFLIP 2026-10-17] 客户端东西方向与 +Y 相反；true 时把 vy 取反（南北不变，东西对调）。</summary>
        public bool FlipMoveY = false;
        /// <summary>[DIR-STRAFE 2026-10-17] 客户端 A/D 与 bit4/bit8 的语义相反；true 时把 right 整体取反（A/D 全部互换）。</summary>
        public bool FlipStrafeX = false;
        /// <summary>[MIRROR 2026-10-17] true = 回发客户端自己的预测位置(REF_LOBBY_KIT/predicted.bin)，
        /// 让移动/落地完全由客户端真实物理决定；服务端只做中继。需同时开启 ps-probe 写该文件。</summary>
        public bool MirrorPredicted = false;
        /// <summary>true = captured（实录运动学，默认）；false = smooth（非实录实验模型）。</summary>
        public bool CapturedMovement
        {
            get { return !string.Equals(MovementModel, "smooth", StringComparison.OrdinalIgnoreCase); }
        }

        /// <summary>
        /// [2026-11-15] true = pmove（用自研共享模拟层 Pmove.cs，结构对齐 3.19 客户端 PmoveSingle）。
        /// 与 captured 互斥；默认关，因为 captured 是已经在实机上跑通的基线。
        /// </summary>
        public bool PmoveMovement
        {
            get { return string.Equals(MovementModel, "pmove", StringComparison.OrdinalIgnoreCase); }
        }

        /// <summary>
        /// [2026-11-15] movement_model=pmove 时使用的碰撞世界文件
        /// （schema 同 _map_extract/coop_train_collision_approx.json：ground_z / world_bounds / clips[]）。
        /// 空 = 只用出生平面（GroundPlaneWorld）。**这是近似碰撞，不是地图 BSP。**
        /// </summary>
        public string CollisionFile = null;

        /// <summary>
        /// [2026-11-16] pmove 的 dmz/tdmz 速度档（0x415690 闸门）：buttons&amp;2 → ×1.5，否则 ×0.5。
        /// 只有 gametype 前缀为 dmz/tdmz 时客户端才这么做；默认关。
        /// </summary>
        public bool PmoveDmzScales = false;

        // ---- 模式/队伍/计分（M0/M1）----
        /// <summary>0 = 用模式默认值（FFA 30 / TDM 75）。</summary>
        public int ModeScoreLimit = 0;
        /// <summary>秒；0 = 用模式默认（FFA/TDM 600，Coop 不限）。</summary>
        public double ModeTimeLimitSec = 0;
        public int ModeRoundLimit = 0;
        public int TeamCount = 2;
        public bool FriendlyFire = false;
        public int SpawnProtectionMs = 2000;
        /// <summary>[3.19 cfg] scr_player_maxhealth / healthregentime / healthregenrate。</summary>
        public int MaxHealth = 100;
        public int HealthRegenDelayMs = 5000;
        public double HealthRegenRate = 100.0;
        /// <summary>出生点列表；空 = 只用 spawn。</summary>
        public readonly List<double[]> SpawnPoints = new List<double[]>();
        /// <summary>武器定义 JSON（空 = 内置表）。形态见 WeaponRegistry.cs 顶部注释。</summary>
        public string WeaponDefsFile = null;

        /// <summary>
        /// 加载真实武器表后是否重编成紧凑索引 1..N。
        /// 客户端武器表（0x1988B50）是按已装载 zone 压缩出的紧凑索引，
        /// 与 JSON 的 id（1000000+asset_index，121..8508）不同空间；
        /// 不重编直接发出去必然越界 -> 无 viewmodel -> Com_Error(178) -> cancelConnect。
        /// </summary>
        public bool WeaponRenumberCompact = false;

        /// <summary>重编时优先选进背包的武器名（逗号分隔，支持子串匹配）。</summary>
        public string[] WeaponBackpackNames = null;

        // ---- 背包（客户端武器表索引，逗号分隔）----
        // 空 = 用 WeaponRegistry 内置默认。非空时覆盖内置默认，且不做名字重编。
        // ★ 默认值来自**唯一可玩正样本** REF_LOBBY_KIT/battle_server.py:1153
        //   注释 "owned=[1157,1158,317]、weapon=1157"。这不是猜的。
        public int[] WeaponBackpack1 = null;
        public int[] WeaponBackpack2 = null;
        /// <summary>连杀奖励阈值（升序；达到第 i 个给第 i+1 档奖励）。默认 3/5/7。</summary>
        public int[] KillstreakThresholds = new int[] { 3, 5, 7 };
        /// <summary>开局选哪个背包（1/2）。</summary>
        public int PlayerBackpack = 1;
        // ---- 目标模式（M3）----
        public readonly List<double[]> ObjectivePoints = new List<double[]>();
        public double ObjectiveRadius = 96.0;
        public double PlantTimeSec = 3.0;
        public double DefuseTimeSec = 5.0;
        public double BombTimerSec = 30.0;
        // ---- PVE（M4）----
        public int PveWaves = 5;
        public int PveBotsPerWave = 4;
        public int PveBotHealth = 100;
        public double PveBotSpeed = 120.0;
        public int PveBotDamage = 10;
        public int PveBotAttackMs = 1000;
        public double PveBotRange = 1500.0;
        public double PveWaveDelaySec = 3.0;

        /// <summary>
        /// [2026-11-16] clipmap 碰撞的 contents mask（默认 player = 0x02814011，取自客户端调用点）。
        /// 只对 collision_file 是 clipmap schema 生效；设为 all 即旧行为（所有 brush 都挡）。
        /// 解析支持 "player" / "all" / "bullet" / 0x 十六进制 / 用 | 组合。
        /// </summary>
        public int CollisionContents = ClipContents.PlayerSolid;

        // ---- 权威会话描述符（战斗地址下发通道）----
        // 客户端"去哪台战斗服"的地址由 21/5 findSessions 的 session 对象下发（不是 mmbook）。
        // 战斗服必须给出**与本机实际监听地址/端口一致**的描述符，并让大厅使用同一份。
        /// <summary>会话对象里的权威端点 IP:port。必须等于本机实际监听地址，否则客户端连不上。</summary>
        public string SessionEndpoint = null;      // null => 用 BindAddress:Port
        /// <summary>Reject an advertised session map that differs from the loaded game map.</summary>
        public bool RequireSessionMapMatch = false;
        /// <summary>会话对象里的地图名（258B 记录用）。</summary>
        public string SessionMapName = "mp_crash_tropical";
        /// <summary>session_map 配置为空/auto：地图必须跟随客户端 active_room，禁止回退固定图。</summary>
        public bool SessionMapAuto = false;
        /// <summary>只接受不早于该 UTC 时间的 active_room.json（防上一局残留地图冒充本局）。</summary>
        public DateTime RoomMinMtimeUtc = DateTime.MinValue;
        /// <summary>会话对象里的 GameType（258B 记录用；三方实测值 0）。</summary>
        public int SessionGameType = 0;
        public int SessionMaxPlayers = 18;
        public int SessionCurrentPlayers = 1;
        /// <summary>21/5 mission session 对象的地址块布局。</summary>
        public global::Codol.Combat.Codol.SessionAddrLayout SessionAddrLayout =
            global::Codol.Combat.Codol.SessionAddrLayout.Extended67;
        /// <summary>21/5 mission session 对象里的 playlist（null => 1）。</summary>
        public int? SessionPlaylist = null;
        /// <summary>权威会话描述符的导出目录（相对可执行文件所在目录）。空 = 不导出。</summary>
        public string SessionExportDir = "session_descriptor";

        /// <summary>解析出会话端点（默认取 BindAddress:Port）。</summary>
        public void SessionEndpointParts(out string ip, out int port)
        {
            ip = BindAddress; port = Port;
            if (string.IsNullOrEmpty(SessionEndpoint)) return;
            string s = SessionEndpoint.Trim();
            int c = s.LastIndexOf(':');
            if (c <= 0 || c == s.Length - 1)
                throw new ArgumentException("session_endpoint 格式必须是 IPv4:port");
            string a = s.Substring(0, c);
            int p;
            if (!int.TryParse(s.Substring(c + 1), NumberStyles.Integer, CultureInfo.InvariantCulture, out p) ||
                p < 1 || p > 65535 || global::Codol.Combat.Codol.CodolProtocol.IpToBytes(a) == null)
                throw new ArgumentException("session_endpoint 格式必须是有效 IPv4:port");
            ip = a; port = p;
        }

        // ---- 安全 ----
        public string SecurityKeyHex = "";
        /// <summary>可选：每次密钥交换前重读的 16B 密钥文件（大厅 21/1 客户端自生成键的镜像）。</summary>
        public string SecurityKeyFile = "";
        /// <summary>
        /// true = 允许旧的"16×00 / 缺失即回 16×01"静默兜底（隔离对照用）。
        /// 默认 false：解析器会把来源和 SHA-256 打进日志，避免三份 key 互不一致还无人发现。
        /// </summary>
        public bool LegacyKeyResolution = false;
        /// <summary>true = KX 使用的 key 与描述符不一致且重导出失败时拒绝 KX（默认 false=只报 ERROR）。</summary>
        public bool SessionDescriptorStrict = false;
        /// <summary>会话密钥（P-224）是否每次启动重新生成。</summary>
        public bool EphemeralServerKey = true;

        // ---- 观测 ----
        public LogLevel LogLevel = LogLevel.Info;
        public string LogFile = "logs/combat_server.log";

        // ---- 运行时开关（与参考实现同名的 .cfg 键）----
        public bool ClientAuthoritativeMovement;
        public bool SpawnFromMap;
        public bool StaticSpawn;
        public bool OmitViewAngles;
        public bool LegacySlotEvents;
        public bool EmitIdx45;
        public bool EmitIdx219;
        /// <summary>写 idx53 altWeapon（变形武器；会改变字段序，默认关）。</summary>
        public bool EmitAltWeapon;
        public double[] DirBias;
        /// <summary>进场 blob 目录（snap_prime_n.txt + snapv00.bin…）。默认 config。</summary>
        public string SnapPrimeDir = "config";
        /// <summary>进场帧数：-1 = 读 dir/snap_prime_n.txt；0 = 关闭；&gt;0 = 强制帧数。</summary>
        public int SnapPrimeN = -1;
        /// <summary>引擎宿主自算的 configStringChecksum 文件（dedi 写、本服读并下发）。</summary>
        public string CsChecksumFile = "config/cs_checksum.txt";
        /// <summary>
        /// ★ 2026-12-13：客户端自己的门控值文件（nt10 NCS 采样器实时写 run kit\client_checksum.txt）。
        /// 默认关闭；config 里 use_client_checksum_echo=1 时启用。启用后优先读它，
        /// 把客户端算出的值原样回发，避免服务端 fallback 与客户端门控不一致。
        /// </summary>
        public string ClientChecksumFile = "";
        public bool UseClientChecksumEcho = false;
        /// <summary>找不到 client_checksum.txt 时的有界等待（毫秒）；0=不等待（默认）。</summary>
        public int WaitClientChecksumMs = 0;
        /// <summary>玩家背包/角色边车（大厅 loadout 同构；不存在 = 用内置背包）。</summary>
        public string LoadoutFile = "config/loadout.json";
        // ---- 快照 Section 4：per-client clientInfo（角色外观，0x471560）----
        // 线格式见 src/Codol/ClientInfo.cs。默认关闭 = 与旧行为逐字节相同。
        /// <summary>true = 在快照 clientInfos 段下发本会话的角色外观（进入世界后、变化时）。</summary>
        public bool ClientInfoEnable = false;
        /// <summary>modelIndex（clientState +0x150，4 位，有效 1..0xF；零售实测 6/7/8）。</summary>
        public int ClientInfoModelIndex = 6;
        /// <summary>faction（+0x154，1 位，0..1）。</summary>
        public int ClientInfoFaction = 0;
        /// <summary>female（+0x158，1 位，0..1）。</summary>
        public int ClientInfoFemale = 0;
        /// <summary>color（字段 56，5 位，有效 0..3）。</summary>
        public int ClientInfoColor = 0;
        /// <summary>team（字段 36，11 位；必须 1/2，否则客户端 sub_53F5F0 返回 0）。</summary>
        public int ClientInfoTeam = 1;
        /// <summary>bodyModel（字段 40，10 位；模型 configstring 带基址 2568 的索引）。</summary>
        public int ClientInfoBodyModel = 0;
        /// <summary>loadout 未给角色物品时的回退 characterItemId（字段 20，16 位）。</summary>
        public int ClientInfoCharacterItem = 0;
        /// <summary>384 位装备掩码的 12 个 u32；null = 全 0（客户端用该角色默认套装）。</summary>
        public int[] ClientInfoMask = null;
        /// <summary>控制面 DedicatedControl（TCP 28961）。默认关闭。</summary>
        public bool ControlEnable = false;
        public int ControlPort = 28961;
        /// <summary>控制面共享令牌（0 = 不校验）。请求头 reserved 字段携带。</summary>
        public uint ControlToken = 0;

        public string ConfigPath;
        // ---- gamestate 动态房间适配 ----
        public string GameStateMap = "";
        // ★ 2026-12-11：默认留空 = **跟随 active_room.json 的 game_type**（客户端所选模式的真实值，
        //   如 war）。原默认 "coop" 非空会让 ForRoom 覆盖房间的 war -> coop，war 客户端因此
        //   报 `178 <weapon>` 黑屏（gametype 武器 configstring 不匹配）。见 codol-cobra-ffar-178 记录。
        public string GameStateGameType = "";
        /// <summary>run_codol_001\runs 目录：取最新 run 的 kit\active_room.json 作为地图来源。</summary>
        public string GameStateRoomDir = "";
        /// <summary>大厅显式下发的房间配置固定路径（优先于目录扫描）。</summary>
        public string GameStateRoomFile = "";
        /// <summary>
        /// 是否往 gamestate 的 CS_WEAPONS(5362) 追加 config/cs_weapons.txt 里的武器名。
        /// ★ 默认 false：2026-11-17 实测加条目后客户端停在 clientState=7 且不回 gamestateupdate。
        /// </summary>
        public bool CsWeaponsEnable = false;

        public byte[] SecurityKey()
        {
            // 显式配置优先：即使全 0 也是合法值（大厅侧 battle_security_key.txt 可能是 16×00）。
            // 只有"留空/非法"才回落实机默认 16×01。
            if (SecurityKeyHex != null && SecurityKeyHex.Trim().Length == 32)
            {
                try
                {
                    byte[] b = new byte[16];
                    bool allZero = true;
                    for (int i = 0; i < 16; i++)
                    {
                        b[i] = byte.Parse(SecurityKeyHex.Trim().Substring(i * 2, 2), NumberStyles.HexNumber);
                        if (b[i] != 0) allZero = false;
                    }
                    // ★ 2026-12-11 可靠性修复：16×00 不是合法密钥。
                    //   客户端(build 3.19)/参考实现约定零值等价于 16×01；服务端零值直通会让
                    //   派生出的 transport key 与客户端不同 → 每个数据帧 reason=hmac 被拒
                    //   （combat_server.log 实证 key=全 0 后整段 hmac 全拒）。全 0 一律回落 16×01。
                    if (!allZero) return b;
                }
                catch (FormatException) { }
                catch (OverflowException) { }
            }
            return global::Codol.Combat.Codol.CodolProtocol.DefaultSecurityKey;
        }

        /// <summary>
        /// [KEY 2026-11-18] 在 GameStateRoomDir（run_codol_001\runs）下取**最新 run** 的
        /// kit\battle_security_key.txt。
        ///
        /// 为什么必须这样做（昨天 11-17 的实跑证据）：
        ///   源 kit 里的 battle_security_key.txt 是占位 `0000…0000`，
        ///   但运行期链会把它改写成**客户端本次真实生成的 16B 键**
        ///   （ONCE_20261117_201647\kit\battle_security_key.txt = 8fb912856e9ba4aa…）。
        ///   战斗服必须读这一份，否则派生出的 transport key 必然与客户端不同 ——
        ///   表现为 DTLS 握手成功（cookie/ack 都过）但每个数据帧 `reason=hmac` 被拒。
        ///
        /// run 目录名是 ONCE_yyyyMMdd_HHmmss，字典序即时间序，取最大即可。
        /// </summary>
        private string ResolveRunSecurityKeyFile()
        {
            if (GameStateRoomDir == null || GameStateRoomDir.Trim().Length == 0) return null;
            try
            {
                if (!Directory.Exists(GameStateRoomDir)) return null;
                string[] dirs = Directory.GetDirectories(GameStateRoomDir);
                var runs = new System.Collections.Generic.List<string>();
                foreach (string d in dirs)
                {
                    // ★ 只认 ONCE_yyyyMMdd_HHmmss —— runs 下还混着 WEAPON_*/FROZEN_* 等
                    //   非轮次目录，按字典序会误取（实测取到 WEAPON_FREEDOM_JUSTICE_20261026）。
                    string name = Path.GetFileName(d);
                    if (name.StartsWith("ONCE_", StringComparison.Ordinal)) runs.Add(d);
                }
                runs.Sort(StringComparer.Ordinal);          // 名称即时间序（近似）
                // ★ 2026-12-11：不能只取"字典序最新目录"——目录名新不代表里面的键就是本局的。
                //   改为在所有 ONCE_* 的 kit\battle_security_key.txt 里取 **文件 mtime 最新** 的那份，
                //   尽量贴近"本次对局刚写出的键"，避免读到 100 分钟前旧局的过期键导致 hmac 全拒。
                string best = null; DateTime bestT = DateTime.MinValue;
                foreach (string r in runs)
                {
                    string f = Path.Combine(Path.Combine(r, "kit"), "battle_security_key.txt");
                    if (!File.Exists(f)) continue;
                    DateTime t = File.GetLastWriteTimeUtc(f);
                    if (best == null || t >= bestT) { best = f; bestT = t; }
                }
                if (best != null) return best;
            }
            catch (Exception) { }
            return null;
        }

        /// <summary>一次会话密钥解析的结果：值 + 来源 + 指纹（用于日志/描述符一致性校验）。</summary>
        public sealed class SessionIdentity
        {
            public byte[] Key;
            /// <summary>key_file / config / default / file-zero。</summary>
            public string Source;
            /// <summary>实际读取的文件（没有则为 null）。</summary>
            public string KeyFile;
            /// <summary>key 的 SHA-256（对 16 字节原始值，小写 hex）。</summary>
            public string Sha256;
            /// <summary>文件 mtime（UTC ticks）；config/default 为 0。</summary>
            public long Generation;
        }

        public static string Sha256Hex(byte[] data)
        {
            if (data == null) return "";
            using (SHA256 sha = SHA256.Create())
            {
                byte[] h = sha.ComputeHash(data);
                StringBuilder s = new StringBuilder(h.Length * 2);
                for (int i = 0; i < h.Length; i++) s.Append(h[i].ToString("x2", CultureInfo.InvariantCulture));
                return s.ToString();
            }
        }

        private static bool TryParseKeyHex(string hex, out byte[] key)
        {
            key = null;
            if (hex == null) return false;
            hex = hex.Trim();
            if (hex.Length != 32) return false;
            byte[] b = new byte[16];
            try
            {
                for (int i = 0; i < 16; i++)
                    b[i] = byte.Parse(hex.Substring(i * 2, 2), NumberStyles.HexNumber, CultureInfo.InvariantCulture);
            }
            catch (FormatException) { return false; }
            catch (OverflowException) { return false; }
            key = b;
            return true;
        }

        private static bool AllZero(byte[] b)
        {
            if (b == null) return true;
            for (int i = 0; i < b.Length; i++) if (b[i] != 0) return false;
            return true;
        }

        /// <summary>
        /// 单一会话密钥解析器（P0-1）。
        ///
        /// 优先级：
        ///   1) security_key_file（显式配置且存在）；
        ///   2) 最新 ONCE_* run 的 kit\battle_security_key.txt（大厅 21/1 写入的本局客户端键）；
        ///   3) sv_securitykey（显式配置）；
        ///   4) 16×01（实机默认；全 0 按客户端约定等价于 16×01）。
        ///
        /// 与旧实现的关键差别：**永远把来源 + SHA-256 打出来**，并且把同一个结果同时用于
        /// ECDH 派生和描述符导出。旧实现里 SecurityKey() 与 LiveSecurityKey() 是两条路，
        /// 实测会出现 descriptor=0101…、KX=3aa08e… 的静默分裂。
        /// </summary>
        public SessionIdentity ResolveSessionIdentity(Logger log, bool verbose)
        {
            SessionIdentity id = new SessionIdentity();
            string src = null;
            if (!string.IsNullOrEmpty(SecurityKeyFile) && File.Exists(SecurityKeyFile))
                src = SecurityKeyFile;
            else
                src = ResolveRunSecurityKeyFile();

            if (src != null)
            {
                try
                {
                    byte[] b;
                    if (TryParseKeyHex(File.ReadAllText(src), out b))
                    {
                        id.Generation = File.GetLastWriteTimeUtc(src).Ticks;
                        id.KeyFile = src;
                        if (AllZero(b))
                        {
                            // 客户端约定：全 0 == 16×01。保留该语义，但必须显式记录来源。
                            id.Source = "file-zero";
                            id.Key = global::Codol.Combat.Codol.CodolProtocol.DefaultSecurityKey;
                            if (verbose && log != null)
                                log.Warn("KEY", "会话键文件为全 0 -> 按客户端约定使用 16×01 source=" + src);
                        }
                        else
                        {
                            id.Source = "key_file";
                            id.Key = b;
                        }
                        id.Sha256 = Sha256Hex(id.Key);
                        if (verbose && log != null)
                            log.Info("KEY", "resolved source=" + id.Source + " file=" + src +
                                             " sha256=" + id.Sha256 + " key=" + HexOf(id.Key));
                        return id;
                    }
                    if (log != null) log.Warn("KEY", "会话键文件不是 32 位 hex，忽略: " + src);
                }
                catch (Exception e)
                {
                    if (log != null) log.Warn("KEY", "读会话键文件失败(" + src + "): " + e.Message);
                }
            }

            byte[] cfgKey;
            if (TryParseKeyHex(SecurityKeyHex, out cfgKey) && !AllZero(cfgKey))
            {
                id.Source = "config";
                id.Key = cfgKey;
                id.Sha256 = Sha256Hex(cfgKey);
                if (verbose && log != null)
                    log.Info("KEY", "resolved source=config sha256=" + id.Sha256 + " key=" + HexOf(cfgKey));
                return id;
            }

            id.Source = LegacyKeyResolution ? "legacy-default" : "default";
            id.Key = global::Codol.Combat.Codol.CodolProtocol.DefaultSecurityKey;
            id.Sha256 = Sha256Hex(id.Key);
            if (verbose && log != null)
                log.Warn("KEY", "resolved source=" + id.Source + "（未找到本局客户端键；使用 16×01）sha256=" +
                                 id.Sha256);
            return id;
        }

        private static string HexOf(byte[] b)
        {
            StringBuilder s = new StringBuilder(b.Length * 2);
            for (int i = 0; i < b.Length; i++) s.Append(b[i].ToString("X2", CultureInfo.InvariantCulture));
            return s.ToString();
        }

        /// <summary>兼容旧调用：每次 KX 前重读，返回解析出的 16B 键。</summary>
        public byte[] LiveSecurityKey(Logger log)
        {
            return ResolveSessionIdentity(log, true).Key;
        }

        public static ServerConfig Load(string path, string[] args, Logger log)
        {
            ServerConfig c = new ServerConfig();
            c.ConfigPath = path;

            // 1) 配置文件
            if (path != null && File.Exists(path))
            {
                foreach (string raw in File.ReadAllLines(path))
                {
                    string line = StripInlineComment(raw).Trim();
                    if (line.Length == 0 || line[0] == '#' || line.StartsWith("//")) continue;
                    int eq = line.IndexOf('=');
                    if (eq <= 0) continue;
                    string k = line.Substring(0, eq).Trim();
                    string v = line.Substring(eq + 1).Trim();
                    c.Apply(k, v, log);
                }
                log.Info("CONFIG", "已载入 " + path);
            }
            else
            {
                log.Warn("CONFIG", "配置文件不存在，使用内置默认值: " + path);
            }

            // 2) 命令行覆盖（+set key value / key=value）
            for (int i = 0; i < args.Length; i++)
            {
                if (args[i] == "+set" && i + 2 < args.Length)
                {
                    c.Apply(args[i + 1], args[i + 2], log);
                    i += 2;
                }
                else if (args[i].StartsWith("--") && args[i].Contains("="))
                {
                    int eq = args[i].IndexOf('=');
                    c.Apply(args[i].Substring(2, eq - 2), args[i].Substring(eq + 1), log);
                }
                else if (args[i] == "--config" && i + 1 < args.Length)
                {
                    i++;
                    if (File.Exists(args[i]))
                    {
                        foreach (string raw in File.ReadAllLines(args[i]))
                        {
                            string line = StripInlineComment(raw).Trim();
                            if (line.Length == 0 || line[0] == '#' || line.StartsWith("//")) continue;
                            int e2 = line.IndexOf('=');
                            if (e2 <= 0) continue;
                            c.Apply(line.Substring(0, e2).Trim(), line.Substring(e2 + 1).Trim(), log);
                        }
                        c.ConfigPath = args[i];
                    }
                }
            }
            return c;
        }

        /// <summary>
        /// 去掉行内注释：第一个**行首或前面是空白**的 '#' 起为注释。
        /// 这样 'session_playlist =   # 留空 = 1' 与 'log_file = logs/a#b.log' 都能正确解析
        /// （前者是注释，后者 '#' 紧邻非空白，属于值的一部分）。
        /// </summary>
        private static string StripInlineComment(string s)
        {
            if (string.IsNullOrEmpty(s)) return s;
            for (int i = 0; i < s.Length; i++)
            {
                if (s[i] == '#' && (i == 0 || char.IsWhiteSpace(s[i - 1])))
                    return s.Substring(0, i);
            }
            return s;
        }

        /// <summary>
        /// 解析重连策略。off = 从不恢复（默认）；identity = 仅按 `\xuid\` 恢复。
        /// 任何无法识别的值 -> Off **并记 WARN**（不静默启用状态恢复）。
        /// </summary>
        private static ReconnectMode ParseReconnectMode(string v, Logger log)
        {
            string s = (v == null) ? "" : v.Trim().ToLowerInvariant();
            if (s == "identity" || s == "xuid" || s == "on") return ReconnectMode.Identity;
            if (s == "off" || s == "none" || s == "0") return ReconnectMode.Off;
            if (log != null) log.Warn("CFG", "未知 reconnect_policy='" + s + "' -> 回退 Off（不恢复）");
            return ReconnectMode.Off;
        }

        private static bool Bool(string v)
        {
            string s = v.Trim().ToLowerInvariant();
            return s == "1" || s == "true" || s == "on" || s == "yes";
        }

        /// <summary>逗号/空格/分号分隔的整数列表；空串返回 null（= 用内置默认）。</summary>
        private static int[] ParseIntList(string v, string key)
        {
            string[] p = v.Replace(',', ' ').Replace(';', ' ')
                            .Split(new char[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
            if (p.Length == 0) return null;
            int[] r = new int[p.Length];
            for (int i = 0; i < p.Length; i++)
                r[i] = int.Parse(p[i], CultureInfo.InvariantCulture);
            return r;
        }

        /// <summary>12 个 u32（十进制或 0x 十六进制）；数量必须恰好 count，否则 null。</summary>
        private static int[] ParseU32List(string v, int count)
        {
            string[] p = (v ?? "").Replace(',', ' ').Replace(';', ' ')
                            .Split(new char[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
            if (p.Length != count) return null;
            int[] r = new int[count];
            for (int i = 0; i < count; i++)
            {
                string t = p[i].Trim();
                if (t.StartsWith("0x", StringComparison.OrdinalIgnoreCase))
                    r[i] = unchecked((int)uint.Parse(t.Substring(2), NumberStyles.HexNumber, CultureInfo.InvariantCulture));
                else
                    r[i] = unchecked((int)uint.Parse(t, NumberStyles.Integer, CultureInfo.InvariantCulture));
            }
            return r;
        }

        private static double[] Vec3(string v)
        {
            string[] p = v.Replace(',', ' ').Split(new char[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
            if (p.Length < 3) return null;
            double[] r = new double[3];
            for (int i = 0; i < 3; i++)
            {
                double d;
                if (!double.TryParse(p[i], NumberStyles.Float, CultureInfo.InvariantCulture, out d)) return null;
                r[i] = d;
            }
            return r;
        }

        public void Apply(string key, string value, Logger log)
        {
            string k = key.ToLowerInvariant();
            try
            {
                switch (k)
                {
                    case "bind": case "net_ip": BindAddress = value; break;
                    case "port": case "net_port": Port = int.Parse(value, CultureInfo.InvariantCulture); break;
                    case "netchan_challenge": NetchanChallenge = byte.Parse(value.Trim(), NumberStyles.Integer, CultureInfo.InvariantCulture); break;
                    case "tick_hz": TickHz = double.Parse(value, CultureInfo.InvariantCulture); break;
                    case "snap_hz": SnapshotHz = double.Parse(value, CultureInfo.InvariantCulture); break;
                    case "max_frame_time": MaxFrameTime = double.Parse(value, CultureInfo.InvariantCulture); break;
                case "snap_pad": SnapshotPadBytes = int.Parse(value, CultureInfo.InvariantCulture); break;
                case "snap_pad_step": SnapshotPadStep = int.Parse(value, CultureInfo.InvariantCulture); break;
                case "snap_pad_max": SnapshotPadMax = int.Parse(value, CultureInfo.InvariantCulture); break;
                case "snap_pad_every": SnapshotPadEvery = int.Parse(value, CultureInfo.InvariantCulture); break;
                    case "map": case "mapname": MapName = value; break;
                    case "gametype": case "g_gametype": GameType = value; break;
                    case "sv_maxclients": case "maxclients": MaxClients = int.Parse(value, CultureInfo.InvariantCulture); break;
                    case "handshake_timeout_ms": HandshakeTimeoutMs = double.Parse(value, CultureInfo.InvariantCulture); break;
                    case "sv_timeout_ms": SessionTimeoutMs = double.Parse(value, CultureInfo.InvariantCulture); break;
                    case "reconnect_policy": ReconnectPolicy = ParseReconnectMode(value, log); break;
                    case "reconnect_window_ms": ReconnectWindowMs = double.Parse(value, CultureInfo.InvariantCulture); break;
                    case "gamestate_file": GameStateFile = value; break;
                    case "gamestate_map": GameStateMap = value.Trim(); break;
                    case "gamestate_gametype": GameStateGameType = value.Trim(); break;
                    case "gamestate_room_dir": GameStateRoomDir = value.Trim(); break;
                    case "gamestate_room_file": GameStateRoomFile = value.Trim(); break;
                    case "cs_weapons_enable": CsWeaponsEnable = Bool(value); break;
                    case "gamestate_version": GameStateVersion = int.Parse(value, CultureInfo.InvariantCulture); break;
                    case "gamestate_field4": GameStateField4 = int.Parse(value, CultureInfo.InvariantCulture); break;
                    case "gamestate_fieldc": GameStateFieldC = int.Parse(value, CultureInfo.InvariantCulture); break;
                    case "gamestate_field8": GameStateField8 = int.Parse(value, CultureInfo.InvariantCulture); break;
                    case "verified_entry_snapshot": case "enable_verified_entry_snapshot": EnableVerifiedEntrySnapshot = Bool(value); break;
                    case "sv_securitykey": SecurityKeyHex = value; break;
                    case "security_key_file": SecurityKeyFile = value.Trim(); break;
                    case "legacy_key_resolution": LegacyKeyResolution = Bool(value); break;
                    case "session_descriptor_strict": SessionDescriptorStrict = Bool(value); break;
                    // ---- 权威会话描述符 ----
                    case "session_endpoint":
                        SessionEndpoint = string.IsNullOrEmpty(value.Trim()) ? null : value.Trim();
                        break;
                    case "session_map":
                        // 空 / auto = 启动时跟随 active_room.json（与 gamestate 同一个来源）。
                        SessionMapName = (value == null) ? "" : value.Trim();
                        if (string.Equals(SessionMapName, "auto", StringComparison.OrdinalIgnoreCase))
                            SessionMapName = "";
                        SessionMapAuto = string.IsNullOrEmpty(SessionMapName);
                        break;
                    case "require_session_map_match": RequireSessionMapMatch = Bool(value); break;
                    case "session_gametype": SessionGameType = int.Parse(value, CultureInfo.InvariantCulture); break;
                    case "session_maxplayers": SessionMaxPlayers = int.Parse(value, CultureInfo.InvariantCulture); break;
                    case "session_currentplayers": SessionCurrentPlayers = int.Parse(value, CultureInfo.InvariantCulture); break;
                    case "session_playlist":
                        SessionPlaylist = string.IsNullOrEmpty(value.Trim())
                            ? (int?)null
                            : int.Parse(value, CultureInfo.InvariantCulture);
                        break;
                    case "session_export_dir": SessionExportDir = value; break;
                    case "session_addr_layout":
                        {
                            string s = value.Trim().ToLowerInvariant();
                            if (s == "67" || s == "extended" || s == "extended67")
                                SessionAddrLayout = global::Codol.Combat.Codol.SessionAddrLayout.Extended67;
                            else
                                SessionAddrLayout = global::Codol.Combat.Codol.SessionAddrLayout.Normal24;
                            break;
                        }
                    case "spawn": { double[] v = Vec3(value); if (v != null) Spawn = v; break; }
                    case "spawn_z_offset": SpawnZOffset = double.Parse(value, CultureInfo.InvariantCulture); break;
                    case "walk_speed": WalkSpeed = double.Parse(value, CultureInfo.InvariantCulture); break;
                    case "gravity": Gravity = double.Parse(value, CultureInfo.InvariantCulture); break;
                    case "jump_velocity": JumpVelocity = double.Parse(value, CultureInfo.InvariantCulture); break;
                    case "movement_model":
                        {
                            string ms = value.Trim().ToLowerInvariant();
                            if (ms == "pmove") MovementModel = "pmove";
                            else MovementModel = (ms == "smooth") ? "smooth" : "captured";
                            break;
                        }
                    case "vertical_sim": VerticalSim = Bool(value); break;
                    case "collision_file": CollisionFile = value.Trim(); break;
                    case "pmove_dmz_scales": PmoveDmzScales = Bool(value); break;
                    case "mode_score_limit": ModeScoreLimit = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "mode_time_limit": ModeTimeLimitSec = double.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "mode_round_limit": ModeRoundLimit = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "team_count": TeamCount = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "friendly_fire": FriendlyFire = Bool(value); break;
                    case "max_health": MaxHealth = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "health_regen_delay_ms": HealthRegenDelayMs = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "health_regen_rate": HealthRegenRate = double.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "spawn_protection_ms": SpawnProtectionMs = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "spawn_points":
                        {
                            SpawnPoints.Clear();
                            string[] parts = value.Split(new char[] { ';' }, StringSplitOptions.RemoveEmptyEntries);
                            foreach (string part in parts)
                            {
                                double[] v = Vec3(part);
                                if (v != null) SpawnPoints.Add(v);
                            }
                            break;
                        }
                    case "weapon_defs_file": WeaponDefsFile = value.Trim(); break;
                    case "weapon_renumber_compact": WeaponRenumberCompact = Bool(value); break;
                    case "weapon_backpack_names":
                        {
                            var parts = new List<string>();
                            foreach (string s in value.Split(','))
                            {
                                string t = s.Trim();
                                if (t.Length > 0) parts.Add(t);
                            }
                            WeaponBackpackNames = parts.Count > 0 ? parts.ToArray() : null;
                            break;
                        }
                    case "weapon_backpack1": WeaponBackpack1 = ParseIntList(value, "weapon_backpack1"); break;
                    case "weapon_backpack2": WeaponBackpack2 = ParseIntList(value, "weapon_backpack2"); break;
                    case "killstreak_thresholds":
                        {
                            // 空/非法不覆盖默认 {3,5,7}；只取正数并升序。
                            int[] l = ParseIntList(value, "killstreak_thresholds");
                            if (l != null && l.Length > 0)
                            {
                                var pos = new List<int>();
                                foreach (int x in l) if (x > 0) pos.Add(x);
                                pos.Sort();
                                if (pos.Count > 0) KillstreakThresholds = pos.ToArray();
                            }
                        }
                        break;
                    case "player_backpack": PlayerBackpack = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "objective_points":
                        {
                            ObjectivePoints.Clear();
                            string[] parts = value.Split(new char[] { ';' }, StringSplitOptions.RemoveEmptyEntries);
                            foreach (string part in parts)
                            {
                                double[] v = Vec3(part);
                                if (v != null) ObjectivePoints.Add(v);
                            }
                            break;
                        }
                    case "objective_radius": ObjectiveRadius = double.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "plant_time": PlantTimeSec = double.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "defuse_time": DefuseTimeSec = double.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "bomb_timer": BombTimerSec = double.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "pve_waves": PveWaves = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "pve_bots_per_wave": PveBotsPerWave = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "pve_bot_health": PveBotHealth = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "pve_bot_speed": PveBotSpeed = double.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "pve_bot_damage": PveBotDamage = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "pve_bot_attack_ms": PveBotAttackMs = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "pve_bot_range": PveBotRange = double.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "pve_wave_delay": PveWaveDelaySec = double.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "collision_contents":
                        {
                            int m;
                            if (ClipContents.TryParse(value, out m)) CollisionContents = m;
                            else if (log != null) log.Warn("CONFIG", "collision_contents 无法解析，保持默认: " + value);
                            break;
                        }
                    case "omit_motion": OmitMotionAlways = Bool(value); break;
                    case "flip_move_y": FlipMoveY = Bool(value); break;
                    case "flip_strafe_x": FlipStrafeX = Bool(value); break;
                    case "mirror_predicted": MirrorPredicted = Bool(value); break;
                    case "log_level":
                        {
                            string s = value.Trim().ToLowerInvariant();
                            if (s == "trace") LogLevel = LogLevel.Trace;
                            else if (s == "debug") LogLevel = LogLevel.Debug;
                            else if (s == "warn") LogLevel = LogLevel.Warn;
                            else if (s == "error") LogLevel = LogLevel.Error;
                            else LogLevel = LogLevel.Info;
                            break;
                        }
                    case "log_file": LogFile = value; break;
                    // ---- 参考实现同名开关 ----
                    case "client_movement": ClientAuthoritativeMovement = Bool(value); break;
                    case "spawn_from_map": SpawnFromMap = Bool(value); break;
                    case "snap_prime_dir": SnapPrimeDir = value.Trim(); break;
                    case "snap_prime_n": SnapPrimeN = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "cs_checksum_file": CsChecksumFile = value.Trim(); break;
                    case "client_checksum_file": ClientChecksumFile = value.Trim(); break;
                    case "use_client_checksum_echo": UseClientChecksumEcho = Bool(value); break;
                    case "wait_client_checksum_ms":
                        WaitClientChecksumMs = int.Parse(value, CultureInfo.InvariantCulture);
                        break;
                    case "loadout_file": LoadoutFile = value.Trim(); break;
                    // ---- 快照 clientInfo（角色外观）----
                    case "clientinfo_enable": ClientInfoEnable = Bool(value); break;
                    case "clientinfo_model_index": ClientInfoModelIndex = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "clientinfo_faction": ClientInfoFaction = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "clientinfo_female": ClientInfoFemale = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "clientinfo_color": ClientInfoColor = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "clientinfo_team": ClientInfoTeam = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "clientinfo_body_model": ClientInfoBodyModel = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "clientinfo_character_item": ClientInfoCharacterItem = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "clientinfo_mask":
                        {
                            // 12 个 u32（十进制或 0x 十六进制）；数量不足/非法 -> 抛给统一 catch 并保持 null。
                            int[] v = ParseU32List(value, 12);
                            if (v != null) ClientInfoMask = v;
                            break;
                        }
                    case "control_enable": ControlEnable = Bool(value); break;
                    case "control_port": ControlPort = int.Parse(value.Trim(), CultureInfo.InvariantCulture); break;
                    case "control_token":
                        {
                            string tok = value.Trim();
                            if (tok.StartsWith("0x", StringComparison.OrdinalIgnoreCase))
                                ControlToken = uint.Parse(tok.Substring(2), NumberStyles.HexNumber, CultureInfo.InvariantCulture);
                            else ControlToken = uint.Parse(tok, CultureInfo.InvariantCulture);
                        }
                        break;
                    case "static_spawn": StaticSpawn = Bool(value); break;
                    case "omit_viewangles": OmitViewAngles = Bool(value); break;
                    case "slot_events_legacy": LegacySlotEvents = Bool(value); break;
                    case "idx45": EmitIdx45 = Bool(value); break;
                    case "idx219": EmitIdx219 = Bool(value); break;
                    case "emit_alt_weapon": EmitAltWeapon = Bool(value); break;
                    case "dir_bias":
                        {
                            string[] p = value.Replace(',', ' ').Split(new char[] { ' ' }, StringSplitOptions.RemoveEmptyEntries);
                            if (p.Length >= 1)
                            {
                                double bias = double.Parse(p[0], CultureInfo.InvariantCulture);
                                double scale = (p.Length > 1) ? double.Parse(p[1], CultureInfo.InvariantCulture) : 1.0;
                                DirBias = new double[] { bias, scale };
                            }
                            break;
                        }
                    default:
                        if (log != null) log.Warn("CONFIG", "未知配置项已忽略: " + key);
                        break;
                }
            }
            catch (Exception e)
            {
                if (log != null) log.Error("CONFIG", "配置项解析失败 " + key + "=" + value + " : " + e.Message);
            }
        }

        public global::Codol.Combat.Codol.SnapshotOptions SnapshotOptionsFromConfig()
        {
            global::Codol.Combat.Codol.SnapshotOptions o = new global::Codol.Combat.Codol.SnapshotOptions();
            o.OmitViewAngles = OmitViewAngles;
            o.ClientMovement = ClientAuthoritativeMovement;
            o.SpawnFromMap = SpawnFromMap;
            o.StaticSpawn = StaticSpawn;
            o.LegacySlotEvents = LegacySlotEvents;
            o.EmitIdx45 = EmitIdx45;
            o.EmitIdx219 = EmitIdx219;
            o.IncludeAltWeapon = EmitAltWeapon;
            o.SpawnAt = Spawn;
            o.DirBias = DirBias;
            o.VerifiedEntrySnapshot = EnableVerifiedEntrySnapshot;
            return o;
        }
    }
}
