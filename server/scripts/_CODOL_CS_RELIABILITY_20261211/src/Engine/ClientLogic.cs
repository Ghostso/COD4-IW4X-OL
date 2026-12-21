// CODOL Combat Server v0.1 -- 会话协议逻辑（解码 -> 权威更新 -> 快照编码）
//
// 逐条对齐 REF_LOBBY_KIT/battle_server.py（Python 基准自测 13/13 全绿）:
//   try_build_nat_reply / try_build_init_ack / try_build_key_exchange_ack /
//   read_data / handle_plain / _handle_stats / pump_gamestate / pump_snapshot
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using Codol.Combat.Codol;
using Codol.Combat.Crypto;
using Codol.Combat.Net;

namespace Codol.Combat.Engine
{
    public delegate void PacketSender(byte[] packet, string ip, int port);

    public sealed class ClientLogic
    {
        private readonly ServerConfig _cfg;
        private readonly GameWorld _world;
        private readonly Logger _log;
        private readonly IClock _clock;
        /// <summary>大厅 loadout/角色边车；null = 未提供（用内置背包）。控制面可替换。</summary>
        private LoadoutConfig _loadout;
        /// <summary>控制面线程投递的 loadout；由主循环 Update() 用 Interlocked 取走（避免丢失更新）。</summary>
        private LoadoutConfig _pendingLoadout;
        // [LEN-SCAN 2026-10-16]
        private bool _padLogged;
        private int _padLast = -1;
        private long _snapshotCount;
        private readonly string _mirrorDir = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "..", "..", "..", "..", "REF_LOBBY_KIT");

        private readonly PacketSender _send;

        private readonly Random _rng;
        private readonly byte[] _cookieKey = new byte[16];
        private readonly P224KeyPair _serverKey;
        private byte[] _securityKey;
        /// <summary>最近一次写入描述符的 key 指纹；KX 解析结果变化时原子重导出。</summary>
        private string _descriptorKeySha;
        private string _descriptorMap;
        private readonly SnapshotOptions _snapOpts;

        private readonly Dictionary<string, ClientSession> _byPeer = new Dictionary<string, ClientSession>();
        private readonly Dictionary<string, byte[]> _cookies = new Dictionary<string, byte[]>();
        /// <summary>重连状态缓存。键 = `\xuid\`（**绝不用 ip:port**）。
        /// 值 = PlayerRestoreRecord（按类型不含任何传输/密钥/序列/计时字段）。</summary>
        private readonly Dictionary<string, PlayerRestoreRecord> _reconnect =
            new Dictionary<string, PlayerRestoreRecord>();

        public readonly Stats Counters = new Stats();
        private double _lastStatMs;

        public sealed class Stats
        {
            public int Rx, Nat, Init, KeyEx, Data, Rejected;
            public int UserCommands, ReliableCommands;
            // ---- 生命周期（M1/M5）----
            public int Connected;      // 完成 OOB connect 的会话数
            public int Dropped;        // 主动/cancel 释放的会话数
            public int Timeouts;       // 因超时释放的会话数（握手或静默）
            public int RejectedFull;   // 因 sv_maxclients 已满而拒绝的新会话数
            public int Reused;         // 同一 peer 重发 DTLS init 而未新建槽位的次数
            public int StaleInit;      // 建立传输后又被重发 DTLS init 而忽略的次数
            // ---- 重连状态（身份门控）----
            public int Restored;          // 成功套用重连状态记录的会话数
            public int RestoreMiss;       // 有身份但无（或已消费/不匹配）记录
            public int RestoreNoIdentity; // 策略已开但 connect 未带 `\xuid\`
            public int RestoreExpired;    // 命中记录但已超保留窗口
            public int Remembered;        // 写入重连缓存的记录数
            public int Pruned;            // 因超窗被淘汰的记录数
        }

        public ClientLogic(ServerConfig cfg, GameWorld world, Logger log, IClock clock, PacketSender send, Random rng)
        {
            _cfg = cfg; _world = world; _log = log; _clock = clock; _send = send;
            _rng = (rng != null) ? rng : new Random();
            _securityKey = cfg.SecurityKey();
            _descriptorKeySha = ServerConfig.Sha256Hex(_securityKey);
            _descriptorMap = cfg.SessionMapName;
            _snapOpts = cfg.SnapshotOptionsFromConfig();
            _loadout = LoadoutConfig.Load(cfg.LoadoutFile, _log);
            global::Codol.Combat.Codol.MotionSnapshot.SpeedField = (int)Math.Round(cfg.WalkSpeed);
            // ★ 2026-12-12：ol_bridge 已整体移除（用户指令：移除桥，桥的内容由引擎服原生承担）。
            //   协议（OOB/gamestate/usercmd/快照）全部由本服 C# 原生实现；
            //   位置/移动由 GameWorld 原生积分（client_movement=0 时）或客户端权威；
            //   伤害/击杀/计分/连杀由 GameWorld/GameMode 原生规则层计算。
            _serverKey = P224.GenKeyPair(_rng);
            _rng.NextBytes(_cookieKey);
            _log.Info("KEY", "ECDH P-224 服务端公钥(100B) = " + Hex.Dump(P224.ExportPublicKey(_serverKey.Public), 0, 16) + " ...");
            _log.Info("KEY", "securityKey(16B) = " + Hex.Dump(_securityKey));
        }

        /// <summary>
        /// 控制面（CaptureLoadout / SessionStart / UpdateLoadout）送来的 loadout。
        /// ⚠ 本方法由控制面线程调用：只投递，不遍历会话表；实际应用在主循环 Update()。
        /// </summary>
        public void SetLoadout(LoadoutConfig lc)
        {
            if (lc == null) return;
            System.Threading.Interlocked.Exchange(ref _pendingLoadout, lc);
            if (_log != null)
                _log.Info("LOADOUT", "控制面收到默认 loadout: classes=" + lc.Classes.Count +
                                     " backpack=" + lc.Backpack + " character=" + lc.CharacterIndex +
                                     " (待主循环应用)");
        }

        /// <summary>主循环内应用已投递的 loadout（替换默认并应用到所有会话）。</summary>
        private void ApplyPendingLoadout()
        {
            LoadoutConfig lc = System.Threading.Interlocked.Exchange(ref _pendingLoadout, null);
            if (lc == null) return;
            _loadout = lc;
            int applied = 0;
            foreach (ClientSession s in _byPeer.Values)
            {
                try
                {
                    s.Equipment.Backpack = lc.Backpack;
                    if (lc.ApplyTo(s, _log)) applied++;
                }
                catch (Exception e)
                {
                    if (_log != null) _log.Warn("LOADOUT", "应用到 slot=" + s.Slot + " 失败: " + e.Message);
                }
            }
            if (_log != null)
                _log.Info("LOADOUT", "控制面更新默认 loadout: classes=" + lc.Classes.Count +
                                     " backpack=" + lc.Backpack + " character=" + lc.CharacterIndex +
                                     " 已应用会话=" + applied + "/" + _byPeer.Count);
        }

        public ICollection<ClientSession> Sessions { get { return _byPeer.Values; } }        public int SessionCount { get { return _byPeer.Count; } }

        public ClientSession FindSession(string ip, int port)
        {
            ClientSession s;
            return _byPeer.TryGetValue(ip + ":" + port.ToString(), out s) ? s : null;
        }

        private double NowMs { get { return _clock.NowSeconds * 1000.0; } }

        // ================================================================ 收包入口
        /// <summary>处理一个 UDP 数据报。对应参考实现 main() 里的收包分派。</summary>
        public void HandlePacket(byte[] pkt, string ip, int port)
        {
            Counters.Rx++;
            if (Counters.Rx <= 40 || Counters.Rx % 100 == 0)
                _log.Debug("RX", "#" + Counters.Rx + " " + ip + ":" + port + " len=" + pkt.Length +
                                 " hex=" + Hex.Dump(pkt, 0, Math.Min(128, pkt.Length)));

            ClientSession s = FindSession(ip, port);
            if (s != null && s.HasTransport)
            {
                ushort seq;
                string why;
                byte[] plain = CodolProtocol.TryReadData(pkt, s.TransportKey, s.Cookie, out seq, out why);
                if (plain != null)
                {
                    Counters.Data++;
                    s.LastRxMs = NowMs;
                    HandlePlain(s, plain);
                    return;
                }
                if (why != "type" && why != "short")
                {
                    Counters.Rejected++;
                    _log.Warn("DATA", "拒绝数据帧 peer=" + s.PeerKey + " reason=" + why);
                }
            }

            // 阶段 (1) NAT
            string natWhy;
            byte[] rep = CodolProtocol.TryBuildNatReply(pkt, _cfg.BindAddress, _cfg.Port, out natWhy);
            if (rep != null)
            {
                _send(rep, ip, port);
                Counters.Nat++;
                _log.Info("NAT", "TX NAT reply 29B -> peer=" + ip + ":" + port);
                return;
            }

            // 阶段 (2) DTLS init -> cookie
            ushort ctag, stag;
            byte[] cookie = CodolProtocol.TryBuildInitAck(pkt, _rng, out ctag, out stag);
            if (cookie != null)
            {
                if (_cfg.EphemeralServerKey)
                    CodolProtocol.FinalizeCookie(cookie, ip, port, _cookieKey);
                else
                    CodolProtocol.FinalizeCookie(cookie, ip, port, _cookieKey);
                ClientSession prior = FindSession(ip, port);
                if (prior != null && prior.HasTransport && prior.ClientTag == ctag)
                {
                    // 同一 clientTag 的重发：保持原 cookie，**并把 cookie 再发一次**。
                    //   ★ 2026-12-11 可靠性修复：旧行为只记日志不回包 → 客户端若没收到首次 cookie，
                    //     会永远每秒重发 init 直到握手超时（combat_server.log 实证
                    //     DROP reason=timeout state=TransportReady rx=0）。重复 cookie 对客户端幂等。
                    Counters.StaleInit++;
                    _log.Warn("DTLS", "重发已连接会话的 DTLS cookie（同 clientTag） peer=" + prior.PeerKey +
                                      " state=" + prior.State);
                    _send(prior.Cookie, ip, port);
                    Counters.Init++;
                    prior.LastRxMs = NowMs;
                    return;
                }
                if (prior != null && prior.HasTransport)
                {
                    // [实测 3.19] 客户端换 clientTag 重开会话：必须丢弃旧传输态并重新发 cookie，
                    // 否则客户端会永远重发 init / 超时。槽位与实体复用，不新增。
                    prior.TransportKey = null;
                    // ★ 2026-12-11：换 clientTag = 新一局/换图重连，做**完整**复位（不止 9 个字段），
                    //   否则 GameStateAttempts/FirstSnapshotSeq 残留会让新局永久卡死。
                    prior.ResetForNewRound();
                    _log.Info("DTLS", "客户端重开握手(clientTag 变化) -> 完整复位并重发 cookie peer=" + prior.PeerKey);
                }
                if (prior != null)
                {
                    // 握手未完成时的重发：原地刷新 cookie/tag，复用槽位与玩家实体（不新增、不泄漏）。
                    prior.Cookie = cookie;
                    prior.ServerTag = stag;
                    prior.ClientTag = ctag;
                    prior.State = SessionState.CookieSent;
                    prior.CookieTimeMs = NowMs;
                    prior.LastRxMs = NowMs;
                    _cookies[prior.PeerKey] = cookie;
                    _send(cookie, ip, port);
                    Counters.Init++;
                    Counters.Reused++;
                    _log.Info("DTLS", "TX cookie 38B（重发，复用槽位 " + prior.Slot + "） peer=" + prior.PeerKey +
                                      " serverTag=" + stag);
                    return;
                }
                // 槽位由**权威实体表**分配：实体是唯一真相源，避免"会话数/实体数"两份规则漂移。
                int slot = _world.AllocSlot();
                if (slot < 0)
                {
                    // ★ 2026-12-11：单玩家下，客户端"退出房间再进"会从**新端口**重连；旧会话因大超时
                    //   (sv_timeout_ms=180000，为熬过地图加载) 还占着唯一槽位 → 二次进入被 RejectedFull。
                    //   这里回收"最久未收包"的旧会话再重试分配（仅 sv_maxclients<=1 的单玩家场景）。
                    if (_cfg.MaxClients <= 1 && _byPeer.Count > 0)
                    {
                        ClientSession oldest = null;
                        foreach (ClientSession cs in _byPeer.Values)
                            if (oldest == null || cs.LastRxMs < oldest.LastRxMs) oldest = cs;
                        if (oldest != null)
                        {
                            _log.Info("CONN", "槽位已满 -> 回收旧会话(重连/二次进入) peer=" + oldest.PeerKey);
                            DropSession(oldest, "reclaim");
                            slot = _world.AllocSlot();
                        }
                    }
                }
                if (slot < 0)
                {
                    // sv_maxclients 是硬上限：满了就拒绝，绝不悄悄超卖槽位。
                    Counters.RejectedFull++;
                    _log.Warn("DTLS", "拒绝新会话: 无空闲槽位 sv_maxclients=" + _cfg.MaxClients +
                                      " peer=" + ip + ":" + port);
                    return;
                }
                PlayerState entity = _world.Spawn(slot);   // 槽位冲突会抛异常（调用方 bug，绝不静默覆盖）
                ClientSession ns = new ClientSession(ip, port, slot, entity, _world.Weapons);
                ns.Cookie = cookie;
                ns.ServerTag = stag;
                ns.ClientTag = ctag;
                ns.State = SessionState.CookieSent;
                ns.CookieTimeMs = NowMs;
                // 大厅 loadout/角色：会话建立即写入（客户端随后可能用 mr 命令换背包）。
                if (_loadout != null)
                {
                    ns.Equipment.Backpack = _loadout.Backpack;
                    _loadout.ApplyTo(ns, _log);
                }
                ns.LastRxMs = NowMs;
                _cookies[ns.PeerKey] = cookie;
                _byPeer[ns.PeerKey] = ns;
                _send(cookie, ip, port);
                Counters.Init++;
                _log.Info("DTLS", "TX cookie 38B peer=" + ns.PeerKey + " slot=" + slot + " clientTag=" + ctag + " serverTag=" + stag);
                return;
            }

            // 阶段 (3) cookie + 公钥 -> 114B key ack
            ClientSession pending = FindSession(ip, port);
            if (pending != null)
            {
                CodolProtocol.KeyExchangeInfo kx = CodolProtocol.TryParseKeyExchange(pkt);
                if (kx != null)
                {
                    HandleKeyExchange(pending, kx);
                    return;
                }
            }

            if (pkt.Length > 0)
            {
                Counters.Rejected++;
                _log.Debug("DROP", "未处理的包 type=0x" + pkt[0].ToString("x2") + " len=" + pkt.Length +
                                   " peer=" + ip + ":" + port + (natWhy != null ? " nat=" + natWhy : ""));
            }
        }

        private void HandleKeyExchange(ClientSession s, CodolProtocol.KeyExchangeInfo kx)
        {
            byte[] known = _cookies.ContainsKey(s.PeerKey) ? _cookies[s.PeerKey] : null;
            if (known == null) { Counters.Rejected++; _log.Warn("DTLS", "无 cookie，拒绝 key exchange peer=" + s.PeerKey); return; }
            if (kx.ServerTag != BitConverter.ToUInt16(known, 14))
            {
                Counters.Rejected++;
                _log.Warn("DTLS", "serverTag 不匹配 peer=" + s.PeerKey + " 收到=" + kx.ServerTag +
                                  " 期望=" + BitConverter.ToUInt16(known, 14));
                return;
            }
            for (int i = 0; i < CodolProtocol.CookieLength; i++)
            {
                if (kx.Cookie[i] != known[i])
                {
                    Counters.Rejected++;
                    _log.Warn("DTLS", "cookie 不一致，拒绝 key exchange peer=" + s.PeerKey);
                    return;
                }
            }
            try
            {
                // P0-1：ECDH 与描述符共用同一个解析器；KX 拿到本局客户端键后，
                // 若与最近导出的描述符不同，先原子重导出（temp + File.Replace），
                // 避免“大厅按描述符下发旧 key、数据帧用新 key”的静默丢包。
                ServerConfig.SessionIdentity keyId = _cfg.ResolveSessionIdentity(_log, false);
                byte[] keyNow = keyId.Key;
                bool keyChanged = keyNow == null || keyNow.Length != _securityKey.Length;
                if (!keyChanged)
                {
                    for (int i = 0; i < keyNow.Length; i++)
                        if (keyNow[i] != _securityKey[i]) { keyChanged = true; break; }
                }
                if (keyChanged)
                {
                    _securityKey = keyNow;
                    _log.Info("KEY", "securityKey(16B) 已按会话键文件更新 = " + Hex.Dump(_securityKey) +
                                     " source=" + keyId.Source + " sha256=" + keyId.Sha256);
                }
                // ★ 2026-12-13 动态地图：KX 时 active_room.json 已由客户端 11/4 RoomInfoBag 写好，
                //   会话图必须在此刻重新解析（启动时可能还没选图，且禁止回退固定图）。
                if (_cfg.SessionMapAuto)
                {
                    string rm, rg;
                    if (GameStateAdapt.ResolveRoom(_cfg, out rm, out rg) && !string.IsNullOrEmpty(rm))
                    {
                        if (!string.Equals(_cfg.SessionMapName, rm, StringComparison.OrdinalIgnoreCase))
                        {
                            _cfg.SessionMapName = rm;
                            _log.Info("SESSION", "KX: session_map=auto -> 本局房间图 " + rm + " (gt=" + rg + ")");
                        }
                    }
                    else
                    {
                        _log.Warn("SESSION", "KX: session_map=auto 但 active_room.json 仍不可用（不回退固定图）");
                    }
                }
                bool mapChanged = !string.Equals(_descriptorMap, _cfg.SessionMapName, StringComparison.Ordinal);
                if (keyId.Sha256 != _descriptorKeySha || mapChanged)
                {
                    if (string.IsNullOrEmpty(_cfg.SessionMapName))
                    {
                        _log.Error("SESSION", "描述符未导出：本局会话地图未知（session_map=auto 且 active_room 缺失）");
                        if (_cfg.SessionDescriptorStrict)
                        {
                            Counters.Rejected++;
                            _log.Warn("DTLS", "描述符地图未知且 strict=on，拒绝 key exchange peer=" + s.PeerKey);
                            return;
                        }
                    }
                    else
                    {
                        try
                        {
                            SessionExporter.ExportWithKey(_cfg, _log, _securityKey,
                                keyId.Source, keyId.Generation, keyId.KeyFile);
                            _descriptorKeySha = keyId.Sha256;
                            _descriptorMap = _cfg.SessionMapName;
                        }
                        catch (Exception ex)
                        {
                            _log.Error("SESSION", "描述符重导出失败（key/地图与 descriptor 可能不一致）: " + ex.Message);
                            if (_cfg.SessionDescriptorStrict)
                            {
                                Counters.Rejected++;
                                _log.Warn("DTLS", "描述符与 KX 不一致且 strict=on，拒绝 key exchange peer=" + s.PeerKey);
                                return;
                            }
                        }
                    }
                }
                P224Point peer = P224.ImportPublicKey(kx.ClientPublicKey);
                s.TransportKey = P224.DeriveTransportKey(_serverKey.Private, peer, _securityKey);
            }
            catch (Exception e)
            {
                Counters.Rejected++;
                _log.Warn("DTLS", "密钥交换失败 peer=" + s.PeerKey + " : " + e.Message);
                return;
            }
            byte[] ack = CodolProtocol.BuildKeyAck(known, P224.ExportPublicKey(_serverKey.Public));
            s.Cookie = known;
            s.State = SessionState.TransportReady;
            s.LastRxMs = NowMs;
            _send(ack, s.PeerIp, s.PeerPort);
            Counters.KeyEx++;
            _log.Info("DTLS", "TX key-exchange ack 114B peer=" + s.PeerKey +
                              " transport=" + Hex.Dump(s.TransportKey, 0, 16));
        }

        // ================================================================ 数据帧明文
        public void HandlePlain(ClientSession s, byte[] plain)
        {
            if (CodolProtocol.IsOob(plain))
            {
                string cmd = CodolProtocol.OobCommand(plain);
                _log.Info("OOB", "RX peer=" + s.PeerKey + " cmd=" + Preview(cmd, 80));
                if (cmd == "stats") { HandleStats(s, plain); return; }

                string resp = null;
                if (cmd.StartsWith("getchallenge "))
                {
                    resp = "challengeResponse 1";
                }
                else if (cmd.StartsWith("connect "))
                {
                    resp = "connectResponse";
                    // ★ 实机抓包: 真实客户端 connect 后**不发 gamestateupdate**、也不先发合法 usercmd，
                    //   只等服务端主动下发首个 game state（TX_GAMESTATE 实测 0 次是旧实现的缺陷）。
                    //   因此这里 connect 应答一发出去就安排 game state（+200ms）。
                    bool firstConnect = !s.ConnectDone;
                    if (firstConnect) { s.Stage6Reached = false; s.ClientEnteredMs = -1; }  // [CLIENT-AUTH] 新连接重置
                    if (firstConnect) Counters.Connected++;
                    s.ConnectDone = true;
                    s.State = SessionState.Connected;
                    // 身份：只认 connect 自带的 `\xuid\`（客户端自述，Verified 恒 false）。
                    // 重连状态判定只在**首次** connect 上做一次，重复 connect 不重复套用。
                    s.Identity = PlayerIdentity.FromConnectCommand(cmd);
                    if (firstConnect) TryRestoreOnConnect(s);
                    if (!s.GameStateSent && s.GameStateDueMs < 0)
                        s.GameStateDueMs = NowMs + 200.0;
                }
                else if (cmd == "heartbeat")
                {
                    resp = "heartbeatresponse";
                }
                else if (cmd.StartsWith("gamestateupdate "))
                {
                    int stage;
                    if (!int.TryParse(cmd.Substring("gamestateupdate ".Length).Trim(), out stage)) stage = -1;
                    if (s.GameStateAttempts > 0 && stage >= 1 && stage <= 6) s.GameStateLoading = true;
                    if (stage == 6)
                    {
                        // [ENTRYFIX 2026-10-17] 不要重置快照状态：stage 6 之前已下发的帧已经是有效 entry 基线，
                        // 重置会导致再发一个 first 帧(seq 跳跃)，客户端视为断序 -> ack 永久停在 gamestate seq。
                        // 只确保闸门打开，让既有快照流自然继续。
                        s.Ready = true;
                        if (!s.SnapshotSent) {
                            // ★ 2026-12-12 回退到实机 15/15 进 10 的旧策略：stage 6 立即排首帧。
                            s.SnapshotDueMs = NowMs;
                            s.SnapshotEpochMs = NowMs;
                        }
                        s.GameStateSent = true;
                        s.GameStateDueMs = -1.0;
                        s.Stage6Reached = true;  // [CLIENT-AUTH] 加载完成，可以交给客户端预测
                        // ★ 2026-11-17：真正的"进世界"判据就是这里（客户端回 gamestateupdate 6）。
                        //   之前 ClientEntered 由 netchan ack 置位是错的，会让 gamestate 提前停发。
                        if (!s.ClientEntered)
                        {
                            s.ClientEntered = true;
                            s.ClientEnteredMs = NowMs;
                            _log.Info("SNAPSHOT", "★ Client entered world (stage 6) peer=" + s.PeerKey);
                        }
                        _log.Info("SNAPSHOT", "Client reached stage 6 (Loading Complete)! snapshots continue (sent=" +
                                  (s.SnapshotSent ? "yes" : "no") + ", firstSeq=" + s.FirstSnapshotSeq + ") peer=" + s.PeerKey);
                    }
                    _log.Info("OOB", "RX_GAMESTATE_PROGRESS stage=" + stage);
                }
                else if (cmd.StartsWith("cancelConnect"))
                {
                    // [C 参照] 进图流程中(stage 6 之后)客户端会发 cancelConnect，必须忽略；
                    // stage 6 之前的 cancel 是真正的取消，仍按原语义回收。
                    if (s.Stage6Reached || s.Ready || s.ClientEntered)
                        _log.Info("OOB", "RX_CANCEL_CONNECT peer=" + s.PeerKey + " (post-load, ignored)");
                    else
                    {
                        _log.Info("OOB", "RX_CANCEL_CONNECT peer=" + s.PeerKey);
                        DropSession(s, "cancel");
                    }
                }
                if (resp != null)
                {
                    SendData(s, CodolProtocol.BuildOob(resp));
                    _log.Info("OOB", "TX " + resp);
                }
                return;
            }

            HandleLegacyNetchan(s, plain);
        }

        private static string Preview(string s, int n)
        {
            return (s.Length <= n) ? s : s.Substring(0, n) + "...";
        }

        /// <summary>已有 3.3.3.3 抓包链路（legacy）的 13 字节体格式。</summary>
        private void HandleLegacyNetchan(ClientSession s, byte[] plain)
        {
            if (plain.Length < 14) return;
            uint head = BitConverter.ToUInt32(plain, 0);
            byte serverId = plain[4];
            uint ack = BitConverter.ToUInt32(plain, 5) & 0x1FFFFFFFu;
            uint relAck = BitConverter.ToUInt32(plain, 9);

            byte[] body = new byte[plain.Length - 13];
            Buffer.BlockCopy(plain, 13, body, 0, body.Length);
            int inputMask = (int)((ack ^ 1u ^ serverId) & 0xFF);
            for (int i = 0; i < body.Length; i++) body[i] ^= (byte)inputMask;

            if (s.InputPackets <= 5 || s.InputPackets % 30 == 0 || s.ClientMessageAck != ack)
            {
                _log.Info("NETCHAN", "RX clientSeq=" + head + " serverId=" + serverId + " ack=" + ack +
                                      " relAck=" + relAck + " bodyLen=" + body.Length + " hex=" + Hex.Dump(body, 0, Math.Min(32, body.Length)));
            }

            if (s.ClientMessageAck != ack)
            {
                s.ClientMessageAck = ack;
            }
            if (!s.ClientEntered && s.FirstSnapshotSeq > 0 && ack >= s.FirstSnapshotSeq)
            {
                // ★ 2026-11-17 修正：这里原来直接置 ClientEntered=true，但 ack 只是
                //   netchan 的收包确认号 —— 客户端收到过那个序号的包就会 ack，**不代表
                //   它已经加载完地图进入世界**。实测（killhouse 轮）在客户端仍停在
                //   clientState=7 时就命中这里，于是 PumpGameState 的
                //   `if (s.ClientEntered) return;` 立刻停发 gamestate，客户端永远等不到
                //   后续，卡死在「设置游戏」。
                //   真正的进图判据是客户端回 `gamestateupdate 6`（见 stage==6 分支，
                //   那里置 Stage6Reached）。此处只做记录，不改 ClientEntered。
                s.ClientAckSeen = true;
            }
            if ((head & 0xE0000000u) != 0) return;

            ProcessDecodedNetchanBody(s, body, ack);
        }

        private void ProcessDecodedNetchanBody(ClientSession s, byte[] body, uint ack)
        {
            // (1) 可靠命令
            List<KeyValuePair<uint, string>> reliable = ClientCommandReader.ReadReliable(body);
            foreach (KeyValuePair<uint, string> kv in reliable)
            {
                if (kv.Key <= s.ClientReliableAck || kv.Key > s.ClientReliableAck + 512) continue;
                s.ClientReliableAck = kv.Key;
                s.ClientReliableCommand = kv.Value;
                Counters.ReliableCommands++;
                _log.Info("CMD", "RX reliable seq=" + kv.Key + " command=" + Preview(kv.Value, 120));
                if (s.Equipment.SelectBackpack(kv.Value))
                {
                    // 大厅 loadout（若已提供）覆盖该背包的武器与角色（2026-12-12）。
                    if (_loadout != null) _loadout.ApplyTo(s, _log);
                    _log.Info("CMD", "BACKPACK_SELECTED backpack=" + s.Equipment.Backpack +
                                      " weapon=" + s.Equipment.Selected.Weapon);
                }
            }

            // (2) 用户命令
            try
            {
                UserCommand baseline;
                if (!s.InputBaselines.TryGetValue(ack, out baseline))
                {
                    baseline = new UserCommand();
                }
                ClientCommandReader.ReadInputResult r = ClientCommandReader.ReadInput(body, ack, baseline);
                if ((s.InputPackets <= 5 || s.InputPackets % 30 == 0) && (body.Length > 1 || body.Length == 0 || body[0] != 0x03))
                    _log.Info("USERCMD", "ReadInput parsed inputs=" + r.Inputs.Count + " reliable=" + r.Reliable.Count + " ack=" + ack);
                int n = 0;
                foreach (UserCommand inp in r.Inputs)
                {
                    if (!s.SnapshotSent || (long)inp.Time <= (long)s.ProcessedInputTime) continue;
                    uint elapsed32 = (inp.Time - s.ProcessedInputTime) & 0xFFFFFFFFu;
                    int elapsed = (int)Math.Min((long)elapsed32, 200L);
                    double dt = elapsed * 0.001;
                    s.ProcessedInputTime = inp.Time;
                    s.Player.LastCommandTime = inp.Time;
                    s.Player.Move = inp.Move;
                    s.Player.Buttons = inp.Buttons;
                    if (s.Equipment.Step(inp.Weapon, inp.Buttons, elapsed))
                    {
                        _log.Info("WEAPON", "FIRE weapon=" + s.Equipment.Selected.Weapon +
                                           " clip=" + s.Equipment.Selected.Clip +
                                           " event=" + s.Equipment.EventSequence);
                        // [M0/M2] 开火接线：武器定义（伤害/射程/散布/弹丸）+ 世界遮挡 + 玩家命中
                        WeaponDef def = _world.Weapons.Get(s.Equipment.Selected.Weapon);
                        GameWorld.ShotResult shot;
                        _world.ProcessShot(s.Player, def, out shot);
                    }
                    // [RE 0x41B000] ADS 减速闸门读 ps+0x2CC：把武器状态权威值镜像给 Pmove。
                    s.Player.Pm.WeaponState = s.Equipment.WeaponState;
                    // [RE] weaponDef+0xD08/+0xD0C：ADS 每毫秒速率（供 Pmove 的 0x422A90 路径使用）。
                    WeaponDef curDef = _world.Weapons.Get(s.Equipment.Selected.Weapon);
                    s.Player.Pm.AdsRateInPerMs = (float)curDef.AdsRateInPerMs;
                    s.Player.Pm.AdsRateOutPerMs = (float)curDef.AdsRateOutPerMs;
                    // [RE] weaponDef +0x908/+0x90C/+0x92C/+0x58C/+0x598：愿望速度与瞄准/部署判据。
                    s.Player.Pm.MoveScaleA = (float)curDef.MoveScaleA;
                    s.Player.Pm.MoveScaleB = (float)curDef.MoveScaleB;
                    s.Player.Pm.WeaponAimClass92C = curDef.WeaponAimClass;
                    s.Player.Pm.WeaponClass = curDef.WeaponClass;
                    s.Player.Pm.FireType = curDef.FireType;
                    s.Player.Pm.WeaponStanceMul910 = (float)curDef.StanceTimeMul;
                    // [RE] weaponDef +0x950..+0x97C：视角高度输入（0x423060）。
                    if (curDef.View != null && curDef.View.Length >= 12 && s.Player.Pm.ViewH != null)
                    {
                        for (int vi = 0; vi < 12; vi++) s.Player.Pm.ViewH[vi] = (float)curDef.View[vi];
                    }
                    s.Player.Pitch = inp.Pitch;
                    s.Player.Yaw = inp.Yaw;
                    s.Player.Roll = inp.Roll;
                    s.Player.InputsProcessed++;
                    Counters.UserCommands++;
                    _log.Trace("USERCMD", "time=" + inp.Time + " dt=" + elapsed + " move=0x" + inp.Move.ToString("X") +
                                          " buttons=0x" + inp.Buttons.ToString("X") + " yaw=" + inp.Yaw +
                                          " pos=" + Fmt(s.Player.X) + "," + Fmt(s.Player.Y) + "," + Fmt(s.Player.Z));
                    bool aiming = (inp.Buttons & 0x800) != 0 && s.Equipment.WeaponState != 8 &&
                                  s.Equipment.Selected.Capacity > 0;
                    s.IsAiming = aiming;
                    // [RE] 0x422A90：进入用 +0xD08、退出用 +0xD0C（每毫秒）；无数据时回退 AdsPerSec。
                    double adsRate = aiming ? s.Equipment.Selected.AdsRateInPerMs
                                            : s.Equipment.Selected.AdsRateOutPerMs;
                    if (adsRate <= 0.0) adsRate = s.Equipment.Selected.AdsPerSec / 1000.0;
                    double step = (aiming ? 1.0 : -1.0) * adsRate * dt;
                    s.AimFraction = Math.Max(0.0, Math.Min(1.0, s.AimFraction + step));
                    s.Player.AimFraction = s.AimFraction;
                    n++;
                }
                if (n > 0)
                {
                    s.InputPackets++;
                    if (s.InputPackets <= 5 || s.InputPackets % 20 == 0)
                        _log.Info("USERCMD", "count=" + n + " processedTime=" + s.ProcessedInputTime +
                                             " move=0x" + s.Player.Move.ToString("X") +
                                             " yaw=" + s.Player.Yaw + " pos=" + Fmt(s.Player.X) + "," +
                                             Fmt(s.Player.Y) + "," + Fmt(s.Player.Z));
                }
            }
            catch (TruncatedException e)
            {
                _log.Info("USERCMD", "REJECT_USERCMD reason=" + e.Message);
            }

            s.Ready = true;
            if (!s.GameStateSent && s.GameStateDueMs < 0) s.GameStateDueMs = NowMs + 200.0;
        }

        private static string Fmt(double d) { return d.ToString("0.0", System.Globalization.CultureInfo.InvariantCulture); }

        // ---------------------------------------------------------------- stats
        private void HandleStats(ClientSession s, byte[] plain)
        {
            if (plain.Length < 13) return;
            int index = plain[10];
            int total = BitConverter.ToUInt16(plain, 11);
            if (total < 1 || total > 32768)
            {
                _log.Warn("STATS", "参数非法 index=" + index + " total=" + total + " len=" + plain.Length);
                return;
            }
            int count = (total + 1237) / 1238;
            if (index >= count)
            {
                _log.Warn("STATS", "index 越界 index=" + index + " count=" + count);
                return;
            }
            if (s.ClientStats == null || s.ClientStats.Length != total)
            {
                s.ClientStats = new byte[total];
                s.StatsChunks = new HashSet<int>();
            }
            int n = Math.Min(Math.Min(plain.Length - 13, 1238), total - index * 1238);
            if (n > 0) Buffer.BlockCopy(plain, 13, s.ClientStats, index * 1238, n);
            s.StatsChunks.Add(index);

            int missing = 0;
            for (int i = 0; i < count; i++) if (!s.StatsChunks.Contains(i)) missing |= (1 << i);
            _log.Info("STATS", "index=" + index + " total=" + total + " count=" + count +
                               " len=" + plain.Length + " 已收块=" + s.StatsChunks.Count);
            SendData(s, CodolProtocol.BuildOob("statResponse " + missing));
            if (missing == 0 && !s.StatsSaved)
            {
                s.StatsSaved = true;
                _log.Info("STATS", "STATS_COMPLETE total=" + total);
            }
        }

        // ================================================================ 连接生命周期
        /// <summary>槽位分配的唯一权威在 GameWorld 实体表；此处只转发，避免两份规则漂移。</summary>
        public int AllocSlot() { return _world.AllocSlot(); }

        /// <summary>释放一个会话：回收槽位/玩家实体，并从两张表移除。</summary>
        public void DropSession(ClientSession s, string reason)
        {
            if (s == null || !_byPeer.ContainsKey(s.PeerKey)) return;

            // 顺序很重要：
            // 1) 先在实体仍存活时捕获可恢复状态（Capture 要读未被清零的 VZ 等字段）；
            // 2) 再摘除实体，且必须按 (slot, entityId) 精确匹配 —— 世代不匹配就什么都不做，
            //    这样"持有旧实体引用的旧会话"永远无法误删复用同一槽位的新实体。
            RememberForReconnect(s, reason, NowMs);
            s.Cancelled = true;
            _byPeer.Remove(s.PeerKey);
            _cookies.Remove(s.PeerKey);
            long entityId = (s.Player != null) ? s.Player.EntityId : -1L;
            bool removed = _world.DespawnPlayer(s.Slot, entityId);
            if (reason == "timeout") Counters.Timeouts++;
            else Counters.Dropped++;
            _log.Info("CONN", "DROP peer=" + s.PeerKey + " slot=" + s.Slot + " reason=" + reason +
                              " state=" + s.State + " rx=" + s.InputPackets +
                              " 实体摘除=" + (removed ? "1" : "0(世代不匹配/已不在册)") +
                              " 剩余会话=" + _byPeer.Count + " 在册实体=" + _world.EntityCount);
        }

        /// <summary>
        /// 会话 ↔ 权威实体绑定不变式（回归测试与诊断用）。三条都必须成立：
        /// ① 每个在册会话都持有实体，且该实体正好是其槽位的在册占有者；
        /// ② 实体 Slot 与会话 Slot 一致、实体 Connected=true；
        /// ③ 在册实体与在册会话一一对应（无幽灵实体、无重复引用、无已移除残留）。
        /// </summary>
        public bool CheckConsistency(out string why)
        {
            Dictionary<long, int> bound = new Dictionary<long, int>();
            foreach (ClientSession s in _byPeer.Values)
            {
                if (s.Player == null) { why = "会话无实体 peer=" + s.PeerKey; return false; }
                if (s.Player.Slot != s.Slot)
                {
                    why = "槽位不一致 peer=" + s.PeerKey + " session=" + s.Slot + " entity=" + s.Player.Slot;
                    return false;
                }
                if (!s.Player.Connected) { why = "在册会话的实体 Connected=false peer=" + s.PeerKey; return false; }
                PlayerState cur = _world.GetEntity(s.Slot);
                if (!ReferenceEquals(cur, s.Player))
                {
                    why = "槽位占有者不是该会话的实体 peer=" + s.PeerKey + " slot=" + s.Slot;
                    return false;
                }
                if (bound.ContainsKey(s.Player.EntityId)) { why = "重复实体引用 entityId=" + s.Player.EntityId; return false; }
                bound[s.Player.EntityId] = s.Slot;
            }
            foreach (PlayerState p in new List<PlayerState>(_world.Entities))
            {
                if (p == null) { why = "实体表含 null"; return false; }
                if (!bound.ContainsKey(p.EntityId))
                {
                    why = "实体无会话归属（幽灵实体） slot=" + p.Slot + " entityId=" + p.EntityId;
                    return false;
                }
            }
            if (_world.EntityCount != _byPeer.Count)
            {
                why = "会话数 != 实体数 sessions=" + _byPeer.Count + " entities=" + _world.EntityCount;
                return false;
            }
            why = null;
            return true;
        }

        /// <summary>按握手/静默两种阈值扫描超时会话（每 tick 调用）。</summary>
        public void SweepTimeouts(double now)
        {
            List<ClientSession> snapshot = new List<ClientSession>(_byPeer.Values);
            foreach (ClientSession s in snapshot)
            {
                if (s.Cancelled) continue;
                bool established = s.ConnectDone || s.State >= SessionState.Connected;
                double limit = established ? _cfg.SessionTimeoutMs : _cfg.HandshakeTimeoutMs;
                double idle = now - s.LastRxMs;
                if (idle > limit)
                    DropSession(s, "timeout");
            }
        }

        /// <summary>优雅停机：释放全部会话（不发包，只回收状态）。</summary>
        public void Shutdown()
        {
            List<ClientSession> snapshot = new List<ClientSession>(_byPeer.Values);
            foreach (ClientSession s in snapshot) DropSession(s, "shutdown");
            // 停机即终止保留：重连缓存不得跨服务端生命周期存活。
            _reconnect.Clear();
            // 兜底：即使有会话在 DropSession 中因世代不匹配未摘除实体，也不允许跨停机残留。
            _world.ClearEntities();
            _log.Info("CONN", "SHUTDOWN 会话已清空 connected=" + Counters.Connected +
                              " dropped=" + Counters.Dropped + " timeouts=" + Counters.Timeouts +
                              " full=" + Counters.RejectedFull);
        }

        // ================================================================ 重连状态（身份门控）
        /// <summary>当前重连缓存条目数（测试/诊断用）。</summary>
        public int ReconnectCacheCount { get { return _reconnect.Count; } }

        /// <summary>登记一条可恢复状态。策略 Off / 无身份键 / 未 connect / shutdown 一律不登记。</summary>
        private void RememberForReconnect(ClientSession s, string reason, double nowMs)
        {
            if (_cfg.ReconnectPolicy != ReconnectMode.Identity) return;
            if (s == null || s.Identity == null || !s.Identity.HasKey) return;
            if (!s.ConnectDone) return;                 // 未 connect：没有可恢复的玩法状态
            if (reason == "shutdown") return;           // 停机不保留
            PlayerRestoreRecord rec = PlayerRestoreRecord.Capture(s.Identity, s, reason, nowMs);
            if (rec == null) return;
            _reconnect[rec.Xuid] = rec;
            Counters.Remembered++;
            PruneReconnect(nowMs);
            _log.Info("RECONNECT", "记录玩家状态（仅玩法学字段） " + rec.Summary());
        }

        /// <summary>
        /// 尝试为**首次 connect** 的新会话套用重连状态。
        /// 只按 `\xuid\` 命中；绝不使用 ip:port。命中即一次性消费。
        /// </summary>
        public bool TryRestoreOnConnect(ClientSession s)
        {
            if (_cfg.ReconnectPolicy != ReconnectMode.Identity) return false;
            if (s == null) return false;
            if (s.Identity == null || !s.Identity.HasKey)
            {
                Counters.RestoreNoIdentity++;
                _log.Info("RECONNECT", "策略=Identity 但 connect 未带 `\\xuid\\` -> 不恢复 peer=" + s.PeerKey);
                return false;
            }
            PlayerRestoreRecord rec;
            if (!_reconnect.TryGetValue(s.Identity.Xuid, out rec))
            {
                Counters.RestoreMiss++;
                _log.Info("RECONNECT", "无匹配记录 -> 按新玩家处理 " + s.Identity + " peer=" + s.PeerKey);
                return false;
            }
            _reconnect.Remove(s.Identity.Xuid);         // 一次性消费，避免重复套用
            if (NowMs - rec.ReleasedAtMs > _cfg.ReconnectWindowMs)
            {
                Counters.RestoreExpired++;
                _log.Info("RECONNECT", "记录已超窗(" + _cfg.ReconnectWindowMs + "ms) -> 不恢复 " + rec.Summary());
                return false;
            }
            if (!rec.ApplyTo(s, s.Identity))
            {
                Counters.RestoreMiss++;
                _log.Warn("RECONNECT", "记录套用被拒（身份复核不一致）-> 不恢复");
                return false;
            }
            s.Restored = true;
            Counters.Restored++;
            _log.Info("RECONNECT", "RESTORED（仅玩法字段） " + rec.Summary() + " -> slot=" + s.Slot +
                                  " [传输密钥/cookie/序列号/计时器全部重建，不复用]");
            return true;
        }

        /// <summary>淘汰超窗记录（每 tick 调用，防缓存无界增长）。</summary>
        private void PruneReconnect(double nowMs)
        {
            if (_reconnect.Count == 0) return;
            List<string> dead = null;
            foreach (KeyValuePair<string, PlayerRestoreRecord> kv in _reconnect)
            {
                if (nowMs - kv.Value.ReleasedAtMs > _cfg.ReconnectWindowMs)
                {
                    if (dead == null) dead = new List<string>();
                    dead.Add(kv.Key);
                }
            }
            if (dead == null) return;
            for (int i = 0; i < dead.Count; i++) _reconnect.Remove(dead[i]);
            Counters.Pruned += dead.Count;
        }

        // ================================================================ 发送
        public void SendData(ClientSession s, byte[] plain)
        {
            byte[] pkt = CodolProtocol.BuildData(s.TransportKey, s.Cookie, s.SendSeq, plain);
            s.SendSeq = (ushort)((s.SendSeq + 1) & 0xFFFF);
            _send(pkt, s.PeerIp, s.PeerPort);
            if (plain.Length < 4 || plain[0] != 0xFF)
                _log.Debug("TX", "data seq=" + ((s.SendSeq - 1) & 0xFFFF) + " plain=" + plain.Length + "B peer=" + s.PeerKey);
        }

        // ================================================================ 调度
        /// <summary>每 tick 调用：推进 game state 与快照的下发。</summary>
        private string _lastRoomMap;             // 上一已应用的房间地图（用于检测换图）
        private double _lastRoomCheckMs = -1;
        // 客户端 checksum 回声即时重发：客户端在 stage 1..6 之间写新值，
        // 不能等到下一次 2s 周期才发（那会晚于客户端 stage 6 的门控）。
        private uint _lastClientCk;
        private double _lastClientCkPollMs = -1;

        private void PollClientChecksumEcho(double now)
        {
            if (_cfg == null || !_cfg.UseClientChecksumEcho) return;
            if (_lastClientCkPollMs >= 0 && now - _lastClientCkPollMs < 100.0) return;
            _lastClientCkPollMs = now;
            uint ck; string src;
            if (!GameStateAdapt.TryReadClientChecksumEcho(_cfg, out ck, out src)) return;
            if (ck == _lastClientCk) return;
            bool first = _lastClientCk == 0;
            _lastClientCk = ck;
            _log.Info("GAMESTATE", (first ? "观察到客户端 checksum=0x" : "客户端 checksum 变化 -> 0x") +
                                   ck.ToString("X8", System.Globalization.CultureInfo.InvariantCulture) +
                                   " (来源: " + (src ?? "-") + ")" + (first ? "" : "，立即重发 gamestate"));
            if (first) return;
            // 只对仍可能接收 gamestate 的会话提前排程；已入场/已开始加载的会话不动。
            foreach (ClientSession s in _byPeer.Values)
            {
                if (s.ClientEntered || s.Cancelled || s.GameStateLoading || s.GameStateSent) continue;
                if (!(s.Ready || s.ConnectDone)) continue;
                s.GameStateDueMs = now;
            }
        }

        public void Update()
        {
            double now = NowMs;
            ApplyPendingLoadout();   // 控制面线程投递的 loadout 在主循环内应用
            SweepTimeouts(now);
            PruneReconnect(now);
            PollClientChecksumEcho(now);
            // ★ 2026-12-11 动态换图：房间图变化时，把所有会话复位到加载态并重发新图 gamestate。
            //   客户端会按 gamestateupdate 1..6 重新加载新图（=正常换图流程），而不是永远停在旧图。
            //   服务端在 active_room.json 一旦变化即跟进（客户端选哪张图就用哪张，不写死、不回退）。
            if (now - _lastRoomCheckMs > 1000.0)
            {
                _lastRoomCheckMs = now;
                string rmap, rgt;
                if (GameStateAdapt.ResolveRoom(_cfg, out rmap, out rgt) && !string.IsNullOrEmpty(rmap))
                {
                    string want = GameStateAdapt.BaseMap(rmap);
                    if (_lastRoomMap != null && !string.Equals(_lastRoomMap, want, StringComparison.OrdinalIgnoreCase))
                    {
                        _log.Info("MAP", "房间地图变化 " + _lastRoomMap + " -> " + want + "：复位全部会话并重发 gamestate");
                        foreach (ClientSession s in _byPeer.Values)
                        {
                            s.ResetForNewRound();
                            s.GameStateDueMs = now + 100.0;
                        }
                    }
                    _lastRoomMap = want;
                }
            }
            List<ClientSession> all = new List<ClientSession>(_byPeer.Values);
            foreach (ClientSession s in all)
            {
                if (s.Cancelled) continue;
                PumpGameState(s, now);
                PumpSnapshot(s, now);
            }
            if (now - _lastStatMs >= 30000.0)
            {
                _lastStatMs = now;
                _log.Info("STAT", "收包=" + Counters.Rx + " NAT=" + Counters.Nat + " init=" + Counters.Init +
                                  " keyex=" + Counters.KeyEx + " data=" + Counters.Data +
                                  " 会话=" + _byPeer.Count + " tick=" + _world.TickCount);
            }
        }

        /// <summary>对应 pump_gamestate：按协议模式下发首个权威 game state。</summary>
        public void PumpGameState(ClientSession s, double now)
        {
            // [SEQ-FIX 2026-10-17] 客户端一旦入场（ack 推进过 FirstSnapshotSeq），绝不再补发 gamestate ——
            // 补发会抢 NetchanSeq 号 + 让客户端 netchan 重组器重入加载态，导致后续快照全部丢弃。
            if (s.ClientEntered) return;
            // ★ 2026-12-11 定案（Workflow 复核）：**不要在第 5 次就停**。实测 chap3_a 卡死时
            //   服务器发满 5 次 gamestate 后关闭窗口，而第一帧 type-0 快照在其后才到，客户端
            //   解析器 0x473260 命中 0 次、clientState 冻在 7；chap4_a 成功那轮恰好是"type-0 快照
            //   77ms 先于最后一条 gamestate"。⇒ 一直重发到客户端**明确开始加载**（回了
            //   gamestateupdate stage>=1，GameStateLoading=true）或入场为止，让 type-0 快照必然
            //   夹在每次 gamestate 重发之间把 netchan 喂通。与具体地图无关（无写死、无回退）。
            if (!(s.Ready || s.ConnectDone) || s.GameStateSent || s.Cancelled || s.GameStateLoading ||
                s.GameStateDueMs < 0 || now < s.GameStateDueMs)
                return;
            s.GameStateDueMs = now + 2000.0;
            s.GameStateAttempts++;

            // 按房间地图动态切换世界（有 <map>_clipmap.json 才切；没有则保持当前世界）。
            string rmap, rgt;
            if (GameStateAdapt.ResolveRoom(_cfg, out rmap, out rgt) && !string.IsNullOrEmpty(rmap))
            {
                string want = GameStateAdapt.BaseMap(rmap);
                string why;
                if (!_world.TrySwitchMap(want, out why) &&
                    !string.Equals(_world.MapName, want, StringComparison.OrdinalIgnoreCase))
                    _log.Warn("MAP", "地图 " + want + " 的世界资产不可用: " + why);
            }
            byte[] state = GameStateAdapt.ForRoom(_world.GameState, _cfg, _log);
            if (state == null)
            {
                if (s.GameStateAttempts <= 1)
                    _log.Warn("GAMESTATE", "本局房间图未就绪：暂缓下发 gamestate（session_map=auto，禁止回退固定图）");
                return;
            }
            if (state.Length < 16 || state.Length > 1100) return;
            uint seq = s.NetchanSeq;
            s.NetchanSeq = (seq + 1) & 0xFFFFFFFFu;
            byte[] payload = new byte[4 + state.Length];
            Buffer.BlockCopy(BitConverter.GetBytes(seq), 0, payload, 0, 4);
            Buffer.BlockCopy(state, 0, payload, 4, state.Length);
            int mask = (int)((seq ^ 1u) & 0xFFu);
            for (int i = 8; i < payload.Length; i++) payload[i] ^= (byte)mask;
            SendData(s, payload);
            // ★ 2026-11-17 修正：原来在 `ClientReliableAck > 0` 时就置 GameStateSent=true，
            //   于是客户端一 ACK 就停止重发。但实测客户端**需要收到多次 gamestate 才推进
            //   stage**（货轮成功那轮发了 4 次 seq=1/2/3/5，客户端才回 stage 1..6；
            //   killhouse 那轮 ack=3 来得早，只发了 2 次，客户端永远不回 stage）。
            //   ⇒ 只按"客户端已明确进入加载（GameStateLoading，即已回 gamestateupdate）"
            //     或"重试次数用尽"来停，ACK 不再作为停止条件。
            // ★ 2026-12-11 定案：只在"客户端已明确进入加载"时停发（GameStateLoading 由
            //   gamestateupdate stage 1..6 置位，见 HandlePacket）。**不再因 attempts>=5 停**。
            //   若客户端一直不回 stage，就一直每 2s 重发（250B/2s，代价可忽略），并记录
            //   GAMESTATE_STALL 供定位。这修的是"投递时序/重试窗口"，不是地图内容。
            if (s.GameStateLoading)
            {
                s.GameStateSent = true;
            }
            else if (s.GameStateAttempts == 10)
            {
                _log.Warn("GAMESTATE", "GAMESTATE_STALL 已重发 10 次仍未见客户端 stage —— 继续重发 (map 跟随 active_room)");
            }
            // [SEQ-FIX 2026-10-17] gamestate 允许重发（客户端需要多次收到才推进 stage），
            // 但客户端一旦入场（ClientEntered）由 PumpGameState 开头的守卫拦截，绝不再发。
            // ★ 2026-12-12 回退到实机 15/15 进 10 的旧策略：gamestate 发出后**立即**排首帧（now）。
            if (s.SnapshotDueMs < 0) s.SnapshotDueMs = now;
            _world.GameStatesSent++;
            _log.Info("GAMESTATE", "TX seq=" + seq + " state=" + state.Length + "B (attempt " + s.GameStateAttempts + ")");
        }

        /// <summary>[MIRROR] 读取 nt10 探针写的 predicted.bin: &lt;6f&gt;x,y,z,vx,vy,vz + &lt;I&gt;seq (28B)。
        /// 过期判据 = 文件 mtime &gt; 0.5s（与 battle_server.py::read_predicted 一致）。</summary>
        private bool TryReadPredicted(out double x, out double y, out double z,
                                      out double vx, out double vy, out double vz)
        {
            x = y = z = vx = vy = vz = 0;
            try
            {
                string path = Path.Combine(_mirrorDir, "predicted.bin");
                if (!File.Exists(path)) return false;
                if ((DateTime.UtcNow - File.GetLastWriteTimeUtc(path)).TotalSeconds > 0.5) return false;
                byte[] raw = File.ReadAllBytes(path);
                if (raw.Length < 28) return false;
                x = BitConverter.ToSingle(raw, 0); y = BitConverter.ToSingle(raw, 4); z = BitConverter.ToSingle(raw, 8);
                vx = BitConverter.ToSingle(raw, 12); vy = BitConverter.ToSingle(raw, 16); vz = BitConverter.ToSingle(raw, 20);
                if (x == 0.0 && y == 0.0 && z == 0.0) return false;
                foreach (double v in new double[] { x, y, z, vx, vy, vz })
                    if (double.IsNaN(v) || double.IsInfinity(v) || Math.Abs(v) > 100000.0) return false;
                return true;
            }
            catch { return false; }
        }

        /// <summary>
        /// 把当前 loadout/配置刷进会话的 clientInfo 期望值（不改发送基线）。
        /// 角色 item id 来自 loadout 记录的字 12（characterClasses[idx].slots[0] =
        /// characterItemIds[0]，报告 124/241）；没给时用配置回退值。
        /// 掩码来自 loadout 的 character_mask（大厅按角色 optionList 算好），否则配置，否则全 0。
        /// </summary>
        private void RefreshClientInfo(ClientSession s)
        {
            if (s.ClientInfo == null)
            {
                s.ClientInfo = new ClientInfoState();
                s.ClientInfo.ClientNum = s.Slot;
            }
            ClientInfoState ci = s.ClientInfo;
            ci.ClientNum = s.Slot;
            ci.ModelIndex = _cfg.ClientInfoModelIndex;
            ci.Faction = _cfg.ClientInfoFaction;
            ci.Female = _cfg.ClientInfoFemale;
            ci.Color = _cfg.ClientInfoColor;
            ci.Team = _cfg.ClientInfoTeam;
            ci.BodyModel = _cfg.ClientInfoBodyModel;
            int item = (s.Player != null && s.Player.CharacterItems != null && s.Player.CharacterItems.Length > 0)
                ? s.Player.CharacterItems[0] : 0;
            ci.CharacterItemId = item > 0 ? item : _cfg.ClientInfoCharacterItem;
            int[] mask = (_loadout != null && _loadout.HasCharacterMask) ? _loadout.CharacterMask : _cfg.ClientInfoMask;
            for (int i = 0; i < 12; i++)
                ci.OptionMask[i] = (mask != null && i < mask.Length) ? mask[i] : 0;
        }

        /// <summary>对应 pump_snapshot：使用 3.19 实机抓包确认的线格式。</summary>
        public void PumpSnapshot(ClientSession s, double now)
        {
            if (!s.Ready || s.Cancelled) return;  // [SEQ-FIX 2026-10-17] 快照严格等 stage 6 (Ready=true 由 stage 6 设置)
            double dtMs = 1000.0 / _cfg.SnapshotHz;
            if (s.Cancelled || s.SnapshotDueMs < 0 || now < s.SnapshotDueMs) return;
            if (now - s.LastRxMs > _cfg.SessionTimeoutMs) return;
            if (!_world.IsCurrent(s.Player))
            {
                _log.Warn("SNAPSHOT", "跳过下发: 会话持有的实体非在册实体 peer=" + s.PeerKey +
                                     " slot=" + s.Slot);
                return;
            }
            s.SnapshotDueMs = now + dtMs;
            if (s.SnapshotResetPending)
            {
                if (s.ClientMessageAck >= s.FirstSnapshotSeq && s.FirstSnapshotSeq > 0) s.SnapshotResetPending = false;  // 客户端已确认 entry 帧
                else if (!s.SnapshotSent) s.SnapshotEpochMs = now;                        // 首帧: 保持 serverTime 基准
            }
            // [SEQ-FIX 2026-10-17] 未 entered 时只发 1 帧 entry 快照，等客户端确认后再继续
            // [ENTRY-TIMEOUT 2026-10-17] 只等 1 秒；超时后继续发，否则客户端不确认时永久死锁(cancelConnect)
            if (!s.ClientEntered && s.SnapshotAttempts >= 1 && s.ClientMessageAck < s.FirstSnapshotSeq && now - s.SnapshotEpochMs < 1000.0) return;
            if (!s.SnapshotSent) s.SnapshotEpochMs = now;
            long serverTime = 1000 + (long)Math.Round((now - s.SnapshotEpochMs));
            if (s.ProcessedInputTime > 0 && s.ProcessedInputTime > serverTime)
            {
                serverTime = s.ProcessedInputTime;
            }

            // ★ 客户端权威入场状态机（严格对齐 sv_snapshot_mp.cpp 10290-10335 原生规则）：
            // 1. 在客户端明确回传有效确认（ack >= FirstSnapshotSeq）之前，s.ClientEntered 恒为 false。
            // 2. 期间每一帧快照都是自包含的全量基线帧（first = true, delta = 0, flags = 0x0A [0x08 | 0x02]），
            //    确保持续提供 CL_FirstSnapshot 的 0x02 入场凭证，绝不因尝试次数擅自撤销 0x02 或提前跃迁 delta=1 帧。
            // 3. 一旦客户端确认入场，s.ClientEntered 跃迁为 true，撤销 0x02，转入常规增量帧（delta = 1, flags = 0x04）。
            // ★★ 2026-12-12 实机验证回归：REF 的 `first = not snapshot_sent` 在本客户端上不成立。
            //   客户端在加载期（stage 6 之前）只有 b2=0x08 的全量帧可用；第一帧之后立刻切 0x04
            //   增量帧会被 0x47223F 的"基线未建立"分支丢弃，之后再也建立不起基线 -> 卡 CA_PRIMED(9)。
            //   旧策略（实机 15/15 进 10）：**入场（stage 6）之前每一帧都是全量基线帧**。
            bool first = !s.ClientEntered;
            SnapshotOptions currentOpts = _snapOpts.Clone();   // 用副本，避免就地改污染全局 _snapOpts
            // [CLIENTINFO 2026-12-12] 角色外观（Section 4 clientInfos 0x471560）：
            //   进入世界后按 loadout/配置下发；只在变化时写条目（未变化整条不提，零售语义）。
            //   ⚠ 必须在客户端 clientState 已建立之后（ClientEntered）才发；新一局 ResetBaseline。
            currentOpts.ClientInfo = null;
            if (_cfg.ClientInfoEnable && s.ClientEntered && s.SnapshotSent)
            {
                RefreshClientInfo(s);
                currentOpts.ClientInfo = s.ClientInfo;
                if (!s.ClientInfo.IsValid() && !s.ClientInfoInvalidLogged)
                {
                    s.ClientInfoInvalidLogged = true;
                    _log.Warn("CLIENTINFO", "外观无效，不下发（客户端会整局不可见）: modelIndex=" +
                              s.ClientInfo.ModelIndex + " characterItem=" + s.ClientInfo.CharacterItemId +
                              " team=" + s.ClientInfo.Team + " faction=" + s.ClientInfo.Faction +
                              " color=" + s.ClientInfo.Color + " —— 检查 clientinfo_* 与 loadout character_items[0]");
                }
            }
            // 注：实机走 BuildVerifiedMotionSnapshot，其 idx61 恒 2047（与参考一致）；这里的 OnGround 仅对非实机的 BuildCore 有意义。
            currentOpts.OnGround = s.Player.OnGround;
            // [MIN-TEST 2026-10-15] 单变量 A/B：官方快照头 golden (sv_gamestate_mp.hpp: ServerCommandSnapshot=0,
            // ServerCommandGameState=3, ConfigString=4, Eof=5; ServerCoreTests.cpp:9261-9290 的首帧 = 00|serverTime|00|0x08)
            // 只写 0x08，不叠加 0x02。0x02 源自 恶性病毒禁止使用 原生注释，但 恶性病毒禁止使用 未经本机验证，不作为真理。
            // 原行: currentOpts.SnapshotEntryFlag = !s.ClientEntered;
            currentOpts.SnapshotEntryFlag = false;

            // [MOVEFIX 2026-10-16] 恢复权威移动：入场后不再省略位置/视角下发。
            //   之前 client_movement=1 导致 omit=true（每帧都省），但服务器无移动积分回写，
            //   客户端永远收不到位置更新，表现为走不动、延迟巨大。
            //   现在：client_movement=1 时仅在入场前省略（等待首帧确认），入场后每帧发权威位置。
            // [CLIENT-AUTH 2026-10-17] client_movement=1: entry 帧(第一帧)必须带位置建立基线；
            // 之后所有帧省略位置/速度 -> 客户端自己的预测物理(含重力/碰撞)全权驱动移动与落地。
            // [CLIENT-AUTH 2026-10-17] 加载阶段(未确认入场)必须每帧带位置给客户端初始化实体；
            // 只有客户端确认入场(ClientEntered)后才省略位置，交给它的预测物理驱动。
            // [CLIENT-AUTH-RETRY] 用 ClientEntered(ack 已推进) + 1s 稳定期替代 Stage6Reached。
            //   客户端在本构建里不上报 gamestateupdate stage -> Stage6Reached 永不触发 -> 加载阶段就省略位置 -> 卡"设置游戏"。
            // [CLIENT-AUTH] 加载/入场期**照常发位置**让客户端拿到玩家数据并进世界；入场 + 1s 稳定后才省略
            //   -> 交给客户端自己的 Pmove 预测(且不再被引擎桥覆盖)驱动移动。全程省位置会让客户端卡"等待玩家数据"。
            // ★ 2026-12-12 回退到实机 15/15 进 10 的旧策略：入场 + 1s 稳定后才省略位置。
            //   加载期必须每帧带位置（客户端要用它初始化实体）；REF 的"首帧后立即省略"
            //   会让客户端在等待玩家数据时一直收不到位置。
            bool omit = s.SnapshotSent && _snapOpts.ClientMovement && s.ClientEntered &&
                        s.ClientEnteredMs >= 0 && (now - s.ClientEnteredMs) >= 1000.0;
            // [SPAWN 2026-11-18] ★ spawn_from_map = **连首帧也省略位置/速度**。
            //
            // 旧代码是 `if (SpawnFromMap && !first) omit = false;` —— 只影响非首帧，
            // 首帧依旧把服务端算出来的坐标推给客户端，于是"出生点由地图决定"根本没生效。
            // 结果：服务端在 killhouse 上算出 (48,-572,4) 这类点，客户端被强行放到那里，
            // 直接卡在几何体里。
            //
            // 依据 REF_LOBBY_KIT/battle_server.py 的 SPAWN_FROM_MAP_FLAG（snap_no_origin 同义）：
            //   "连首帧也省略位置 → 客户端保留**地图自带的出生点**（info_player_start）"。
            // 客户端本来就持有地图的出生实体，比我们离线算的准。
            if (_snapOpts.SpawnFromMap) omit = true;

            double px = s.Player.X, py = s.Player.Y, pz = s.Player.Z;
            double pvx = s.Player.VX, pvy = s.Player.VY;
            // [MIRROR 2026-10-17] 回发客户端自己的预测位置：移动/落地/碰撞全由客户端物理决定。
            // 依据 REF_LOBBY_KIT/battle_server.py 的 mirror_predicted.on 实现（第 1315 行附近）。
            if (_cfg.MirrorPredicted && !first)
            {
                double mx, my, mz, mvx, mvy, mvz;
                if (TryReadPredicted(out mx, out my, out mz, out mvx, out mvy, out mvz))
                {
                    // 沿速度前导补偿，限幅 120 单位，避免异常速度把人瞬移出去
                    double lx = mvx * 0.05, ly = mvy * 0.05, lz = mvz * 0.05;
                    double len2 = lx * lx + ly * ly + lz * lz;
                    if (len2 > 120.0 * 120.0)
                    {
                        double k = 120.0 / Math.Sqrt(len2);
                        lx *= k; ly *= k; lz *= k;
                    }
                    px = mx + lx; py = my + ly; pz = mz + lz;
                    pvx = mvx; pvy = mvy;
                    omit = false;
                    s.Player.X = px; s.Player.Y = py; s.Player.Z = pz;
                    s.Player.VX = pvx; s.Player.VY = pvy;
                }
            }
            // ★ 2026-12-12 移除桥后的出生点语义（同批审计结论）：
            //   旧两个分支都以 `_bridge == null` 为条件，删桥会让"入场前每一帧"被 cfg spawn
            //   常量(48,-572,-116)覆盖 —— 那是靶场坐标，换图后会把客户端锁进错误位置。
            //   现在：
            //   · static_spawn=1 才发送静态出生点（参考实现 v32 staticPosition 的显式语义）；
            //   · 其余情况一律使用本服 GameWorld 的权威出生点 s.Player（ComputeSpawnForMap /
            //     SelectSpawn / TrySwitchMap 的结果，按房间地图计算，不写死、不回退）。
            if (_snapOpts.SpawnAt != null && _snapOpts.StaticSpawn)
            {
                px = _snapOpts.SpawnAt[0]; py = _snapOpts.SpawnAt[1]; pz = _snapOpts.SpawnAt[2];
                omit = false;
            }
            // [NO-POS 2026-10-17] 完全不发位置/速度 → 客户端自己的预测物理接管移动、落地、跳跃与方向
            if (_cfg.OmitMotionAlways && !first) omit = true;  // entry 帧必须带位置，否则客户端卡在"正在设置游戏"

            int bits;
            byte[] state;
            if (currentOpts.VerifiedEntrySnapshot)
            {
                // [PMTYPE-FIX 2026-11-18] 发真实 pm_type：玩家 = 5（PM_WalkMove）。
                // 旧代码发 0，客户端跳表落到「只跑武器/计时器」分支，
                // PM_WalkMove(0x415690) 永不执行 ⇒ 方向键失效。
                int pmType = s.Player.IsDead
                    ? global::Codol.Combat.Engine.PmTypes.Dead
                    : global::Codol.Combat.Engine.PmTypes.Normal;
                state = MotionSnapshot.BuildVerifiedMotionSnapshot(s.ClientReliableAck, (uint)serverTime, s.ProcessedInputTime,
                    first, px, py, pz, s.Player.Pitch, s.Player.Yaw, s.Player.Roll,
                    pvx, pvy, s.AimFraction, s.IsAiming, s.Equipment, currentOpts, omit, pmType, out bits);
            }
            else
            {
                state = MotionSnapshot.Build(s.ClientReliableAck, (uint)serverTime, s.ProcessedInputTime,
                    first, px, py, pz, s.Player.Pitch, s.Player.Yaw, s.Player.Roll,
                    pvx, pvy, s.AimFraction, s.IsAiming, s.Equipment, currentOpts, omit, out bits);
            }

            // ★ 2026-12-12 P2（去桥接-位置）：**停用引擎桥快照体替换**。位置/移动交给客户端预测
            //   （omit 差分帧编码已在黄金字节对照 c1delta/c2delta 逐字节证明）。引擎(dedi)保留给后续
            //   权威玩法(命中/计分等)，但**不再**把 server 位置塞进发给客户端的快照（那是橡皮筋根源）。
            //   参考可玩正样本证明：不发玩家实体、客户端自驱也能动/有枪。



            // ★ 2026-12-12 进场 blob（服务端数据，非客户端补丁）：
            //   前 N 帧（snap_prime_n.txt）原样重放 snapv00.bin…，按 first 重写 b2。
            //   这是 2026-11-18/19 实机把 clientState 9(CA_PRIMED)→10(CA_ACTIVE) 的验证机制；
            //   本版编码器输出的首帧（141B，无 idx83/219）实测停在 9。
            //   见 memory codol-snapshot-type0-wire-format-and-black-screen。
            if (s.PrimeLeft < 0)
            {
                int n = _cfg.SnapPrimeN >= 0 ? _cfg.SnapPrimeN : SnapshotPrime.LoadCount(_cfg.SnapPrimeDir);
                s.PrimeBlobs = n > 0 ? SnapshotPrime.LoadBlobs(_cfg.SnapPrimeDir) : null;
                s.PrimeLeft = (s.PrimeBlobs != null) ? n : 0;
                if (n > 0 && s.PrimeBlobs == null)
                    _log.Warn("SNAPSHOT", "进场 blob 开启但 " + _cfg.SnapPrimeDir + " 下没有可用的 snapv00.bin");
                else if (n > 0)
                    _log.Info("SNAPSHOT", "进场 blob 已加载: n=" + n + " blobs=" + s.PrimeBlobs.Length +
                              " dir=" + _cfg.SnapPrimeDir);
            }
            bool usedPrime = false;
            if (s.PrimeLeft > 0 && s.PrimeBlobs != null && s.PrimeBlobs.Length > 0)
            {
                int pick = (int)((serverTime / 4000L) % (long)s.PrimeBlobs.Length);
                byte[] blob = SnapshotPrime.Frame(s.PrimeBlobs[pick], first);
                if (blob != null && blob.Length > 10)
                {
                    state = blob;
                    bits = blob.Length * 8;
                    usedPrime = true;
                    int left = --s.PrimeLeft;
                    if (left == 0 || s.SnapshotAttempts < 5)
                        _log.Info("SNAPSHOT", "prime 进场帧 blob=" + pick + " bytes=" + blob.Length +
                                  " b2=0x" + blob[10].ToString("X2") + " (剩余 " + left + ")");
                }
            }

            // [LEN-SCAN 2026-10-16] 快照体长度扫描实验 (默认关: SnapshotPadBytes/Step 均为 0)
            if (_cfg.SnapshotPadBytes > 0 || _cfg.SnapshotPadStep > 0)
            {
                int pad = _cfg.SnapshotPadBytes;
                if (_cfg.SnapshotPadStep > 0)
                {
                    // 按帧号分档递增 (每 SnapshotPadEvery 帧 +Step, 上限 SnapshotPadMax)
                    long tier = (long)(_snapshotCount / Math.Max(1, _cfg.SnapshotPadEvery));
                    pad = _cfg.SnapshotPadBytes + (int)(tier * _cfg.SnapshotPadStep);
                    if (pad > _cfg.SnapshotPadMax) pad = _cfg.SnapshotPadMax;
                    if (pad < 0) pad = 0;
                }
                if (pad > 0)
                {
                    byte[] padded = new byte[state.Length + pad];
                    Buffer.BlockCopy(state, 0, padded, 0, state.Length);
                    state = padded;
                    if (!_padLogged || pad != _padLast)
                    {
                        _padLast = pad; _padLogged = true;
                        _log.Warn("LENSCAN", "快照体 padding = " + pad + "B -> state=" + state.Length +
                                             "B (tier=" + (pad - _cfg.SnapshotPadBytes) / Math.Max(1, _cfg.SnapshotPadStep) + ")");
                    }
                }
            }

            // [CLIENTINFO 2026-12-12] 本帧确实带上了外观条目才提交基线；进场 blob 替换了
            //   编码体时不能提交（客户端没收到），下一帧会重新写入。
            if (!usedPrime && currentOpts.ClientInfo != null && currentOpts.ClientInfo.LastWriteHadEntry)
            {
                ClientInfoState ci = currentOpts.ClientInfo;
                _log.Info("CLIENTINFO", "TX clientInfo clientNum=" + ci.ClientNum + " model=" + ci.ModelIndex +
                                        " item=" + ci.CharacterItemId + " team=" + ci.Team +
                                        " body=" + ci.BodyModel + " color=" + ci.Color +
                                        " mask0=0x" + ci.OptionMask[0].ToString("X8"));
                ci.MarkSent();
            }

            uint seq = s.NetchanSeq;
                s.NetchanSeq = (seq + 1) & 0xFFFFFFFFu;
                if (first && s.FirstSnapshotSeq == 0) s.FirstSnapshotSeq = seq;
                byte[] payload = new byte[4 + state.Length];
                Buffer.BlockCopy(BitConverter.GetBytes(seq), 0, payload, 0, 4);
                Buffer.BlockCopy(state, 0, payload, 4, state.Length);
                // [MASK-RELIABLE 2026-10-17] 恢复 battle_server.py 的掩码语义：
                //   mask 初值 = (seq ^ 1) & 0xFF，且当客户端有可靠命令时**逐字节混入**该命令：
                //   mask ^= (cmd[(i-8) % len(cmd)] << ((i-8) & 1)) & 0xFF
                // 之前误改成纯 seq^1，导致客户端一旦发出可靠命令（进图后必然发生，如 "s"）
                // 后续快照全部解不开，ack 永久冻结、位置不再更新 —— 表现就是延迟巨大/橡皮筋。
                int mask = (int)((seq ^ 1u) & 0xFFu);
                byte[] cmd = System.Text.Encoding.ASCII.GetBytes(s.ClientReliableCommand ?? "");
                for (int i = 8; i < payload.Length; i++)
                {
                    if (cmd.Length > 0)
                        mask = (mask ^ ((cmd[(i - 8) % cmd.Length] << ((i - 8) & 1)) & 0xFF)) & 0xFF;
                    payload[i] ^= (byte)mask;
                }
            SendData(s, payload);
            _snapshotCount++;   // [LEN-SCAN 2026-10-16] 供长度扫描分档

            UserCommand baseCmd = new UserCommand();
            baseCmd.Pitch = s.Player.Pitch;
            baseCmd.Yaw = s.Player.Yaw;
            baseCmd.Weapon = s.Equipment.Selected.Weapon;
            baseCmd.Buttons = (s.AimFraction != 0.0) ? 0x800u : 0u;
            baseCmd.Word34 = 2047;
            s.InputBaselines[seq] = baseCmd;
            if (seq > 512) s.InputBaselines.Remove(seq - 512);

            s.SnapshotSent = true;
            s.SnapshotAttempts++;
            _world.SnapshotsSent++;
            if (s.SnapshotAttempts <= 5 || s.SnapshotAttempts % 40 == 0)
                _log.Info("SNAPSHOT", "TX seq=" + seq + " serverTime=" + serverTime + " bytes=" + state.Length +
                                      " bits=" + bits + " (第 " + s.SnapshotAttempts + " 帧, omit=" + (omit ? 1 : 0) +
                                      " pos=" + Fmt(px) + "," + Fmt(py) + "," + Fmt(pz) + " yaw=" + s.Player.Yaw + ")");
        }
    }
}

