// CODOL Combat Server v0.1 -- 服务端主体：初始化顺序 / 生命周期 / 主循环
//
// 初始化顺序与生命周期分层参考 CoD4x_Server 的
//   Sys_Initialize -> Com_Init -> SV_Init -> SV_Map -> while(1) SV_Frame
// 形态；**没有任何一行 CoD4x 代码被复制**（详见 docs/LICENSE_POLICY_REUSE.md）。
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Threading;
using Codol.Combat.Net;

namespace Codol.Combat.Engine
{
    /// <summary>显式初始化阶段（每一步失败都可定位）。</summary>
    public enum InitPhase
    {
        None = 0,
        Environment = 1,
        Config = 2,
        Logging = 3,
        MapAssets = 4,
        GameState = 5,
        Transport = 6,
        ProtocolKeys = 7,
        Loop = 8,
        Shutdown = 9
    }

    public sealed class ServerHost : IDisposable
    {
        public readonly ServerConfig Config;
        private Logger _log;
        private UdpTransport _net;
        private GameWorld _world;
        /// <summary>控制面 DedicatedControl（TCP 28961；control_enable=1 才启动）。</summary>
        private DedicatedControlServer _control;
        private ClientLogic _logic;
        private IClock _clock;
        private readonly Random _rng = new Random();
        private volatile bool _stop;
        private Thread _thread;
        private double _lastFrame;
        private double _lastStatsMs;

        private SessionExport _sessionExport;
        public SessionExport SessionExportInfo { get { return _sessionExport; } }

        public InitPhase Phase { get; private set; }
        public string FailReason { get; private set; }
        public long Frames;
        public long Ticks;

        /// <summary>测试用的发送钩子：非 null 时替代真实 UDP 发送。</summary>
        public PacketSender SendOverride;

        /// <summary>测试用的时钟注入：非 null 时替代 SystemClock（离线自测用）。</summary>
        public IClock ClockOverride;

        /// <summary>--max-seconds：>0 时主循环运行 N 秒后自动 RequestStop（可重复验证启动/运行/清理）；0 = 不限。</summary>
        public double RunSecondsLimit = 0.0;

        public ServerHost(ServerConfig cfg)
        {
            Config = cfg;
            Phase = InitPhase.None;
        }

        public Logger Log { get { return _log; } }
        public GameWorld World { get { return _world; } }
        public ClientLogic Logic { get { return _logic; } }

        // ============================================================ 初始化
        /// <summary>按显式阶段初始化。返回 false 时 FailReason 指出失败阶段。</summary>
        public bool Initialize()
        {
            try
            {
                // ---- 阶段 1: 环境 ----
                Phase = InitPhase.Environment;
                LogLine("ENV", "CODOL Combat Server v0.1 pid=" + Process.GetCurrentProcess().Id);
                LogLine("ENV", "runtime=" + Environment.Version + " os=" + Environment.OSVersion +
                               " cwd=" + Directory.GetCurrentDirectory());
                _clock = (ClockOverride != null) ? ClockOverride : (IClock)new SystemClock();

                // ---- 阶段 2: 配置 ----
                Phase = InitPhase.Config;
                // 配置文件已由 Program 载入；这里只做取值校验
                if (Config.TickHz < 1.0 || Config.TickHz > 1000.0)
                    throw new ArgumentException("tick_hz 越界 (要求 1..1000): " + Config.TickHz);
                if (Config.SnapshotHz < 1.0 || Config.SnapshotHz > 1000.0)
                    throw new ArgumentException("snap_hz 越界 (要求 1..1000): " + Config.SnapshotHz);
                if (Config.Port <= 0 || Config.Port > 65535)
                    throw new ArgumentException("port 越界: " + Config.Port);
                if (Config.MaxClients < 1 || Config.MaxClients > 64)
                    throw new ArgumentException("sv_maxclients 越界 (要求 1..64): " + Config.MaxClients);
                if (Config.HandshakeTimeoutMs < 100.0 || Config.HandshakeTimeoutMs > 600000.0)
                    throw new ArgumentException("handshake_timeout_ms 越界 (要求 100..600000): " + Config.HandshakeTimeoutMs);
                if (Config.SessionTimeoutMs < 100.0 || Config.SessionTimeoutMs > 3600000.0)
                    throw new ArgumentException("sv_timeout_ms 越界 (要求 100..3600000): " + Config.SessionTimeoutMs);
                if (Config.ReconnectWindowMs < 0.0 || Config.ReconnectWindowMs > 3600000.0)
                    throw new ArgumentException("reconnect_window_ms 越界 (要求 0..3600000): " + Config.ReconnectWindowMs);
                _log = new Logger(Config.LogFile);
                _log.MinLevel = Config.LogLevel;
                _log.Info("CFG", "bind=" + Config.BindAddress + ":" + Config.Port +
                                 " tick_hz=" + Config.TickHz.ToString(CultureInfo.InvariantCulture) +
                                 " snap_hz=" + Config.SnapshotHz.ToString(CultureInfo.InvariantCulture));
                _log.Info("CFG", "map=" + Config.MapName + " gametype=" + Config.GameType +
                                 " sv_maxclients=" + Config.MaxClients);
                _log.Info("CFG", "sv_maxclients=" + Config.MaxClients +
                                 " handshake_timeout_ms=" + Config.HandshakeTimeoutMs.ToString(CultureInfo.InvariantCulture) +
                                 " sv_timeout_ms=" + Config.SessionTimeoutMs.ToString(CultureInfo.InvariantCulture));
                _log.Info("CFG", "reconnect_policy=" + Config.ReconnectPolicy +
                                 " reconnect_window_ms=" + Config.ReconnectWindowMs.ToString(CultureInfo.InvariantCulture) +
                                 (Config.ReconnectPolicy == ReconnectMode.Off
                                     ? "  (不恢复状态: 默认策略。启用需明确配置 reconnect_policy=identity)"
                                     : "  (仅按 xuid 恢复玩法字段；xuid 为客户端自述，未校验)"));
                _log.Info("CFG", "netchan_challenge=" + Config.NetchanChallenge);

                // 会话端点必须与**实际监听**地址/端口一致：客户端拿它去连，且它同时是
                // ECDH 派生里 securityKey 的来源场景。不一致时不能静默——这会让"连上但
                // 传输密钥不同、静默丢包"，是最难定位的一类故障。
                string sepIp; int sepPort;
                Config.SessionEndpointParts(out sepIp, out sepPort);
                bool sameEp = (sepPort == Config.Port) &&
                              (sepIp == Config.BindAddress || Config.BindAddress == "0.0.0.0");
                ServerConfig.SessionIdentity sid = Config.ResolveSessionIdentity(_log, true);
                _log.Info("SESSION", "会话端点 " + sepIp + ":" + sepPort +
                                     " 地址块布局=" + Config.SessionAddrLayout +
                                     " securityKey=" + global::Codol.Combat.Codol.CodolClientReplay.BytesToHex(sid.Key) +
                                     " key_source=" + sid.Source + " key_sha256=" + sid.Sha256);
                if (!sameEp || sepIp == "0.0.0.0")
                    throw new ArgumentException("会话端点必须是可连接地址且与监听端口一致: " +
                                                sepIp + ":" + sepPort + " vs " + Config.BindAddress + ":" + Config.Port);
                // [MAPFIX 2026-12-13] session_map 空 = 跟随 active_room.json（与 gamestate 同一来源）。
                // ★ 只接受 2 分钟内的 active_room，防止上一局残留地图冒充本局。
                //   这是“相对服务器启动时刻”的固定下界；本局在启动后写的 active_room
                //   永远满足，不会在对局中途过期。
                Config.RoomMinMtimeUtc = DateTime.UtcNow.AddSeconds(-120);
                bool haveSessionMap = !string.IsNullOrEmpty(Config.SessionMapName);
                if (Config.SessionMapAuto)
                {
                    string rmap, rgt;
                    if (GameStateAdapt.ResolveRoom(Config, out rmap, out rgt) && !string.IsNullOrEmpty(rmap))
                    {
                        Config.SessionMapName = rmap;
                        haveSessionMap = true;
                        _log.Info("SESSION", "session_map=auto -> 房间图 " + rmap + " (gt=" + rgt + ")");
                    }
                    else
                    {
                        Config.SessionMapName = "";
                        haveSessionMap = false;
                        _log.Warn("SESSION", "session_map=auto 且 active_room.json 未就绪：等待客户端选图；" +
                                             "启动阶段不导出描述符（禁止回退固定地图）");
                    }
                }
                // [MAPFIX 2026-12-09] 按 **BSP 基础名** 比较，而不是全名。
                //   这两个字段本来就不是同一个字符串：
                //     map          = 本服要加载的 zone 资产名（磁盘上是 mp_firingrange_clipmap.json）
                //     session_map  = 21/5 会话对象里下发给客户端的地图名（coop_train_mp_firingrange）
                //   客户端侧名字带 coop_ 前缀是正常的，GameStateAdapt.BaseMap() 就是干这个的
                //   （ClientLogic.PumpGameState 切世界时用的也是 BaseMap）。按全名比会误杀。
                if (Config.RequireSessionMapMatch && haveSessionMap)
                {
                    string baseSession = GameStateAdapt.BaseMap(Config.SessionMapName);
                    string baseWorld = GameStateAdapt.BaseMap(Config.MapName);
                    if (!string.Equals(baseSession, baseWorld, StringComparison.OrdinalIgnoreCase))
                        throw new ArgumentException("session_map 与实际 map 不一致（按 BSP 基础名比较）: " +
                                                    Config.SessionMapName + " -> " + baseSession + " vs " +
                                                    Config.MapName + " -> " + baseWorld);
                    _log.Info("SESSION", "session_map 与 map 一致（BSP 基础名=" + baseWorld + "）: " +
                                         Config.SessionMapName + " vs " + Config.MapName);
                }
                // 把权威描述符落盘：让大厅消费**同一份**字节（地址 + securityKey），
                // 而不是各自硬编码 —— 这是"静默丢包"类故障的结构性预防。
                // ★ 启动时用 bootstrap key（16×01）导出：本进程启动早于本局 run 目录，
                //   “最新 run 的键”必然是上一局的旧键，不能冒充本局权威值。
                //   KX 拿到本局客户端键（21/1 写入）后由 ClientLogic 原子重导出，
                //   JSON 的 key_source/key_sha256 会随 generation 更新。
                if (haveSessionMap)
                    _sessionExport = SessionExporter.Export(Config, _log);
                else
                    _log.Info("SESSION", "权威描述符延后导出：等 KX 时 active_room.json 就绪后原子写出");

                // ---- 阶段 3: 日志（已在阶段 2 建立） ----
                Phase = InitPhase.Logging;

                // ---- 阶段 4: 地图资产 ----
                Phase = InitPhase.MapAssets;

                // ---- 阶段 5: 游戏状态 ----
                Phase = InitPhase.GameState;
                _world = new GameWorld(Config, _log);
                if (!_world.Initialize(FindMapAssetDir()))
                {
                    FailReason = "game state 不可用";
                    Phase = InitPhase.Shutdown;
                    return false;
                }

                // ---- 阶段 6: 传输 ----
                Phase = InitPhase.Transport;
                if (SendOverride == null)
                {
                    _net = new UdpTransport(Config.BindAddress, Config.Port, _log);
                    try { _net.Bind(); }
                    catch (Exception e)
                    {
                        FailReason = e.Message;
                        _log.Error("NET", e.Message);
                        Phase = InitPhase.Shutdown;
                        return false;
                    }
                }
                else
                {
                    _log.Warn("NET", "SendOverride 已设置 —— 使用内存发送钩子（离线自测模式）");
                }

                // ---- 阶段 7: 协议密钥 ----
                Phase = InitPhase.ProtocolKeys;
                _logic = new ClientLogic(Config, _world, _log, _clock, DispatchSend, _rng);

                // ---- 控制面（DedicatedControl，可选；逻辑层已就绪才接载荷回调）----
                if (Config.ControlEnable)
                {
                    _control = new DedicatedControlServer(Config, _log, delegate (LoadoutConfig lc)
                    {
                        if (_logic != null) _logic.SetLoadout(lc);
                    });
                    _control.Start();
                }

                Phase = InitPhase.Loop;
                _log.Info("BOOT", "初始化完成，进入主循环（" +
                                  Config.TickHz.ToString(CultureInfo.InvariantCulture) + " Hz）");
                return true;
            }
            catch (Exception e)
            {
                FailReason = "初始化阶段 " + Phase + " 异常: " + e.Message;
                if (_log != null) _log.Error("BOOT", FailReason + "\n" + e.StackTrace);
                Phase = InitPhase.Shutdown;
                return false;
            }
        }

        /// <summary>找地图资产目录（只登记，不解析 BSP）。</summary>
        private string FindMapAssetDir()
        {
            string[] cands = new string[]
            {
                "map_assets",
                Path.Combine("..", "_map_extract"),
                Path.Combine("..", "..", "..", "_map_extract"),
                "_map_extract",
                Path.Combine("config", "map_assets")
            };
            foreach (string c in cands)
            {
                string full = Path.GetFullPath(c);
                if (Directory.Exists(full)) { _log.Info("MAP", "资产目录: " + full); return full; }
            }
            _log.Warn("MAP", "未找到地图资产目录（map_assets / _map_extract）—— 跳过磁盘登记");
            return null;
        }

        private void LogLine(string cat, string msg)
        {
            if (_log != null) _log.Info(cat, msg);
            else Console.WriteLine("[" + cat + "] " + msg);
        }

        private void DispatchSend(byte[] pkt, string ip, int port)
        {
            if (SendOverride != null) { SendOverride(pkt, ip, port); return; }
            if (_net != null) _net.Send(pkt, ip, port);
        }

        // ============================================================ 主循环
        public void Run()
        {
            double tickInterval = 1.0 / Config.TickHz;
            _lastFrame = _clock.NowSeconds;
            _lastStatsMs = _clock.NowSeconds * 1000.0;
            Stopwatch sw = Stopwatch.StartNew();
            if (RunSecondsLimit > 0.0)
                _log.Info("BOOT", "自动退出已启用 max-seconds=" + RunSecondsLimit.ToString(CultureInfo.InvariantCulture));

            while (!_stop)
            {
                if (RunSecondsLimit > 0.0 && sw.Elapsed.TotalSeconds >= RunSecondsLimit)
                {
                    _log.Info("BOOT", "达到 max-seconds=" + RunSecondsLimit.ToString(CultureInfo.InvariantCulture) +
                                      " -> 请求停止（自动退出）");
                    _stop = true;
                    break;
                }

                double now = _clock.NowSeconds;
                double dt = now - _lastFrame;
                _lastFrame = now;

                if (_net != null)
                {
                    for (int guard = 0; guard < 256; guard++)
                    {
                        byte[] pkt;
                        string ip;
                        int port;
                        if (!_net.TryReceive(4096, out pkt, out ip, out port)) break;
                        try
                        {
                            _logic.HandlePacket(pkt, ip, port);
                        }
                        catch (Exception e)
                        {
                            _log.Error("RX", "处理包异常（会话保持）: " + e.Message);
                        }
                    }
                }

                // 权威帧推进（对应 SV_Frame 的时间步进）：直接遍历**权威实体表**，
                // 不再每帧从会话集合重建玩家列表（那是实体索引不稳定的根因）。
                _world.Frame(dt);
                Frames++;

                // 调度：game state / 快照 / 统计
                _logic.Update();

                Thread.Sleep(1);
            }

            _log.Info("BOOT", "主循环退出 frames=" + Frames + " ticks=" + _world.TickCount +
                              " 用时=" + sw.ElapsedMilliseconds + "ms");
        }

        public void StartBackground()
        {
            _thread = new Thread(delegate () { try { Run(); } catch (Exception e) { FailReason = e.Message; } });
            _thread.IsBackground = true;
            _thread.Name = "codol-combat-loop";
            _thread.Start();
        }

        public void RequestStop() { _stop = true; }

        public void WaitForExit(int ms)
        {
            if (_thread != null) _thread.Join(ms);
        }

        public void Dispose()
        {
            _stop = true;
            if (_thread != null) { try { _thread.Join(2000); } catch { } _thread = null; }
            if (_control != null) { try { _control.Dispose(); } catch { } _control = null; }
            if (_logic != null) { try { _logic.Shutdown(); } catch { } }
            if (_net != null) { _net.Dispose(); _net = null; }
            if (_log != null) { _log.Info("BOOT", "=== 服务端停止 ==="); _log.Dispose(); _log = null; }
        }
    }
}
