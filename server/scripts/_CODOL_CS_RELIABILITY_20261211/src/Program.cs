// CODOL Combat Server v0.1 -- 入口
//
// 用法:
//   CODOLCombatServer.exe --run         [--config config/combat_server.cfg]   启动战斗服
//   CODOLCombatServer.exe --selftest    [--config ...]                        离线自测（不需要游戏）
//   CODOLCombatServer.exe --print-protocol                                    打印协议常量
//   CODOLCombatServer.exe --help
using System;
using System.Globalization;
using System.Collections.Generic;
using System.IO;
using System.Text;
using System.Threading;
using Codol.Combat.Engine;
using Codol.Combat.Net;

namespace Codol.Combat
{
    public static class Program
    {
        public const string Version = "0.1";

        public static int Main(string[] args)
        {
            try { Console.OutputEncoding = new UTF8Encoding(false); } catch { }

            string mode = "--run";
            string configPath = Path.Combine("config", "combat_server.cfg");
            double maxSeconds = 0.0;                       // >0 = --run 在 N 秒后自动退出（可重复验证）
            string dumpPath = null;                        // --dump-snapshot <out.bin> [case]
            string dumpCase = "c1";
            List<string> cfgArgs = new List<string>();     // 传给 ServerConfig.Load 的参数（已剔除 --max-seconds）
            for (int i = 0; i < args.Length; i++)
            {
                string a = args[i];
                if (a == "--selftest" || a == "--run" || a == "--print-protocol" ||
                    a == "--print-session" || a == "--export-session" ||
                    a == "--fingerprint" ||
                    a == "--help" || a == "-h" || a == "--version")
                {
                    mode = a;
                    cfgArgs.Add(a);
                }
                else if (a == "--config" && i + 1 < args.Length)
                {
                    configPath = args[++i];
                    cfgArgs.Add("--config");
                    cfgArgs.Add(configPath);
                }
                else if (a == "--max-seconds")
                {
                    if (i + 1 >= args.Length) return BadMaxSeconds(null);
                    if (!TryParseMaxSeconds(args[++i], out maxSeconds)) return BadMaxSeconds(args[i]);
                }
                else if (a.StartsWith("--max-seconds=", StringComparison.Ordinal))
                {
                    string raw = a.Substring("--max-seconds=".Length);
                    if (!TryParseMaxSeconds(raw, out maxSeconds)) return BadMaxSeconds(raw);
                }
                else if (a == "--dump-snapshot")
                {
                    mode = a;   // 先设 mode：即便缺 path 也不会落回 --run 误启服务器(DumpSnapshot 会打印用法返回 2)
                    if (i + 1 < args.Length && !args[i + 1].StartsWith("--")) dumpPath = args[++i];
                    if (i + 1 < args.Length && !args[i + 1].StartsWith("--")) dumpCase = args[++i];
                }
                else if (a.StartsWith("--config=", StringComparison.Ordinal))
                {
                    configPath = a.Substring("--config=".Length);
                    cfgArgs.Add("--config"); cfgArgs.Add(configPath);
                }
                else
                {
                    cfgArgs.Add(a);
                }
            }

            if (mode == "--help" || mode == "-h")
            {
                Console.WriteLine(HelpText());
                return 0;
            }
            if (mode == "--version")
            {
                Console.WriteLine("CODOL Combat Server v" + Version);
                return 0;
            }
            if (mode == "--print-protocol")
            {
                PrintProtocol();
                return 0;
            }
            if (mode == "--dump-snapshot")
            {
                return DumpSnapshot(dumpPath, dumpCase);
            }
            if (mode == "--print-session")
            {
                return PrintSession(configPath);
            }
            if (mode == "--export-session")
            {
                return ExportSession(configPath);
            }
            if (mode == "--fingerprint")
            {
                return PrintFingerprint();
            }

            Logger log = new Logger(null);
            log.MinLevel = LogLevel.Debug;
            ServerConfig cfg = ServerConfig.Load(configPath, cfgArgs.ToArray(), log);
            log.Dispose();

            if (mode == "--selftest")
                return SelfTest.Run(cfg);

            return RunServer(cfg, maxSeconds);
        }

        private static global::Codol.Combat.Codol.Equipment MakeEquip(bool c2)
        {
            var eq = new global::Codol.Combat.Codol.Equipment();
            eq.Slots.Clear();
            if (c2)
            {
                // 参考 custom2：_Slot(1157,1112,36,59,5) / _Slot(1158,646,15,90,8) / _Slot(317,317,0,800,0)
                eq.Slots.Add(new global::Codol.Combat.Codol.WeaponSlot(1157, 1112, 36, 59, 5.0));
                eq.Slots.Add(new global::Codol.Combat.Codol.WeaponSlot(1158, 646, 15, 90, 8.0));
                eq.Slots.Add(new global::Codol.Combat.Codol.WeaponSlot(317, 317, 0, 800, 0.0));
            }
            else
            {
                eq.Slots.Add(new global::Codol.Combat.Codol.WeaponSlot(1156, 585, 30, 71, 4.0));
            }
            eq.SelectedSlot = 0;
            eq.WeaponTime = 0; eq.WeaponDelay = 0; eq.WeaponState = 0; eq.EventSequence = 0;
            return eq;
        }

        private static int DumpSnapshot(string outPath, string caseName)
        {
            if (string.IsNullOrEmpty(outPath))
            {
                Console.Error.WriteLine("--dump-snapshot 需要 <out.bin> [case]");
                return 2;
            }
            if (string.IsNullOrEmpty(caseName)) caseName = "c1";
            bool c2 = caseName.IndexOf("c2", StringComparison.Ordinal) >= 0;
            bool first = caseName.IndexOf("delta", StringComparison.Ordinal) < 0;
            bool omit = !first;   // delta 用例 = 客户端权威(omit)差分帧
            var eq = MakeEquip(c2);
            var opt = new global::Codol.Combat.Codol.SnapshotOptions();
            opt.OmitViewAngles = false; opt.ClientMovement = false; opt.SpawnFromMap = false;
            opt.StaticSpawn = false; opt.LegacySlotEvents = false; opt.EmitIdx45 = false; opt.EmitIdx219 = false;
            opt.IncludeAltWeapon = false; opt.VerifiedEntrySnapshot = true; opt.OnGround = false;
            int bits;
            byte[] b = global::Codol.Combat.Codol.MotionSnapshot.BuildVerifiedMotionSnapshot(
                0u, 1000u, 0u, first,
                10.0, 20.0, 30.0, 1, 2, 3,
                4.0, 5.0, 0.0, false,
                eq, opt, omit, global::Codol.Combat.Engine.PmTypes.Normal, out bits);
            File.WriteAllBytes(outPath, b);
            Console.WriteLine("dump[" + caseName + "]: bytes=" + b.Length + " bits=" + bits);
            Console.WriteLine("hex: " + BitConverter.ToString(b).Replace("-", " "));
            return 0;
        }

        private static string HelpText()        {
            return string.Join("\n", new string[]
            {
                "CODOL Combat Server v" + Version,
                "  --run              启动战斗服主循环（默认）",
                "  --max-seconds <N>  --run 运行 N 秒后自动退出（可重复验证启动/运行/清理）",
                "  --selftest         运行离线协议自测（不需要游戏/客户端）",
                "  --print-protocol   打印协议常量",
                "  --config <path>    指定配置文件（默认 config/combat_server.cfg）",
                "  +set <key> <value> 命令行覆盖任意配置项",
                "  --version / --help"
            });
        }

        private static void PrintProtocol()
        {
            Console.WriteLine("CODOL Combat Server v" + Version + " -- 线上协议常量（全部来自实机抓包）");
            Console.WriteLine("  (1) NAT 遍历     : " + global::Codol.Combat.Codol.CodolProtocol.NatProbeLength +
                              "B, 首字节 0x0D -> 0x0C");
            Console.WriteLine("  (2) DTLS init    : " + global::Codol.Combat.Codol.CodolProtocol.DtlsInitLength +
                              "B -> cookie " + global::Codol.Combat.Codol.CodolProtocol.CookieLength + "B");
            Console.WriteLine("  (3) 密钥交换     : " + global::Codol.Combat.Codol.CodolProtocol.KeyExchangeLength +
                              "B -> ack " + global::Codol.Combat.Codol.CodolProtocol.KeyAckLength + "B");
            Console.WriteLine("  (4) 数据帧       : 06 02 <serverTag:2> <seq:2> <hmac8> <len:2> <cipher>");
            Console.WriteLine("      securityKey  : " +
                              global::Codol.Combat.Codol.CodolClientReplay.BytesToHex(global::Codol.Combat.Codol.CodolProtocol.DefaultSecurityKey));
            Console.WriteLine("      传输密钥      : SHA1( ECDH-P224共享x(28B BE) || securityKey(16B) ) + 00000000");
            Console.WriteLine("      AES 流计数器  : SHA1( seq(2) || 0000 || serverTag(2) ), 每块 +1");
            Console.WriteLine("      hmac8         : HMAC-SHA1(key24, [0:6] || [14:])[:8]");
            Console.WriteLine("  快照字段序列 : " + string.Join(" ",
                Array.ConvertAll(global::Codol.Combat.Codol.MotionSnapshot.ExpectedIndexOrder, delegate (int v) { return v.ToString(); })));
        }

/// <summary>
        /// 打印本服将要下发的"权威会话描述符"字节。
        /// 用途：把战斗服的地址/securityKey 与大厅 21/5 的回复**逐字节对照**——
        /// 两侧不一致时客户端拿到的传输密钥与本服不同，会表现为"连上但静默丢包"。
        /// </summary>
        /// <summary>CLI 路径：session_map=auto 时从 active_room.json 解析本局地图（禁止回退固定图）。</summary>
        private static void ResolveAutoSessionMap(ServerConfig cfg)
        {
            if (cfg == null || !cfg.SessionMapAuto || !string.IsNullOrEmpty(cfg.SessionMapName)) return;
            cfg.RoomMinMtimeUtc = DateTime.UtcNow.AddSeconds(-600);
            string rm, rg;
            if (GameStateAdapt.ResolveRoom(cfg, out rm, out rg) && !string.IsNullOrEmpty(rm))
                cfg.SessionMapName = rm;
        }

        private static int PrintSession(string configPath)
        {
            Logger log = new Logger(null);
            ServerConfig cfg = ServerConfig.Load(configPath, new string[0], log);
            log.Dispose();
            ResolveAutoSessionMap(cfg);
            SessionExport export;
            try
            {
                export = SessionExporter.Build(cfg);
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine("[FATAL] 打印会话描述符失败: " + ex.Message);
                return 3;
            }
            byte[] rec = export.SessionRecord;
            Console.WriteLine("== matchmaking session 记录 (findSessions queryKind=1) ==");
            Console.WriteLine("  endpoint   : " + export.Endpoint);
            Console.WriteLine("  securityKey: " + global::Codol.Combat.Codol.CodolClientReplay.BytesToHex(export.SecurityKey));
            Console.WriteLine("  length     : " + rec.Length + " (随地图名长度变化)");
            Console.WriteLine("  hex        : " + global::Codol.Combat.Codol.CodolClientReplay.BytesToHex(rec));

            byte[] fr = export.MissionFiringRange;
            byte[] nm = export.MissionNormal;
            Console.WriteLine();
            Console.WriteLine("== 21/5 mission session 对象 ==");
            Console.WriteLine("  靶场(67B 地址块) : " + fr.Length + "B hex=" + global::Codol.Combat.Codol.CodolClientReplay.BytesToHex(fr));
            Console.WriteLine("  普通(" + (cfg.SessionAddrLayout == global::Codol.Combat.Codol.SessionAddrLayout.Extended67 ? "67" : "24") +
                              "B 地址块) : " + nm.Length + "B hex=" + global::Codol.Combat.Codol.CodolClientReplay.BytesToHex(nm));
            return 0;
        }

        /// <summary>
        /// 打印源码指纹（可重复构建的可验证形式）。
        /// 本机 csc 不支持 /deterministic，exe 哈希每次都会变，但源码->二进制的关系是确定的；
        /// 自测会断言该指纹与当前 src 一致。
        /// </summary>
        private static int PrintFingerprint()
        {
            string srcDir = BuildFingerprint.FindSourceDir();
            if (srcDir == null)
            {
                Console.Error.WriteLine("[FATAL] 找不到 src 目录（无法计算源码指纹）");
                return 4;
            }
            string fp = BuildFingerprint.Compute(srcDir);
            Console.WriteLine("SOURCE_DIR=" + srcDir);
            Console.WriteLine("SOURCE_FILES=" + BuildFingerprint.CountSources(srcDir));
            Console.WriteLine("SOURCE_SHA256=" + fp);
            return 0;
        }

        /// <summary>把权威会话描述符写到磁盘，供大厅/校验脚本消费。已存在则覆盖。</summary>
        private static int ExportSession(string configPath)
        {
            Logger log = new Logger(null);
            ServerConfig cfg = ServerConfig.Load(configPath, new string[0], log);
            log.Dispose();
            ResolveAutoSessionMap(cfg);
            try
            {
                Logger l2 = new Logger(null);
                ServerConfig.SessionIdentity sid = cfg.ResolveSessionIdentity(l2, true);
                SessionExport e = SessionExporter.ExportWithKey(
                    cfg, l2, sid.Key, sid.Source, sid.Generation, sid.KeyFile);
                l2.Dispose();
                Console.WriteLine("== 权威会话描述符已导出 ==");
                Console.WriteLine("  目录   : " + e.Written);
                Console.WriteLine("  端点   : " + e.Endpoint);
                Console.WriteLine("  密钥   : " + global::Codol.Combat.Codol.CodolClientReplay.BytesToHex(e.SecurityKey));
                Console.WriteLine("  来源   : " + sid.Source + " sha256=" + sid.Sha256);
                foreach (string f in e.Files) Console.WriteLine("  " + f);
                return 0;
            }
            catch (Exception ex)
            {
                Console.Error.WriteLine("[FATAL] 导出失败: " + ex.Message);
                return 3;
            }
        }

        /// <summary>--max-seconds 允许的最大值（7 天），防止把毫秒/纳秒误当秒。</summary>
        private const double MaxAutoSeconds = 7.0 * 24.0 * 3600.0;

        /// <summary>解析 --max-seconds：必须是 0 &lt; N &lt;= MaxAutoSeconds 的有限秒数。</summary>
        private static bool TryParseMaxSeconds(string raw, out double seconds)
        {
            seconds = 0.0;
            double v;
            if (raw == null) return false;
            if (!double.TryParse(raw, NumberStyles.Float, CultureInfo.InvariantCulture, out v)) return false;
            if (v <= 0.0 || double.IsNaN(v) || double.IsInfinity(v) || v > MaxAutoSeconds) return false;
            seconds = v;
            return true;
        }

        private static int BadMaxSeconds(string raw)
        {
            Console.Error.WriteLine("[FATAL] --max-seconds 非法: '" + (raw ?? "(缺少参数)") +
                                    "' （要求 0 < N <= 604800 秒）");
            return 5;
        }

        private static int RunServer(ServerConfig cfg, double maxSeconds)
        {
            ServerHost host = new ServerHost(cfg);
            host.RunSecondsLimit = maxSeconds;
            if (!host.Initialize())
            {
                Console.Error.WriteLine("[FATAL] 初始化失败 phase=" + host.Phase + " : " + host.FailReason);
                host.Dispose();
                return 2;
            }
            if (maxSeconds > 0.0)
                Console.WriteLine("[*] 自动退出已启用: max-seconds=" +
                                  maxSeconds.ToString(CultureInfo.InvariantCulture) +
                                  "（运行 N 秒后自动停止，用于可重复验证启动/运行/清理）");
            Console.WriteLine("[*] 按 Ctrl+C 停止");
            Console.CancelKeyPress += delegate (object s, ConsoleCancelEventArgs e) { e.Cancel = true; host.RequestStop(); };
            try
            {
                host.Run();
            }
            finally
            {
                host.Dispose();
            }

            // 停机清理自检：会话表 / 权威实体表都必须归零，否则报告为失败（不静默）。
            int sessions = (host.Logic != null) ? host.Logic.SessionCount : -1;
            int entities = (host.World != null) ? host.World.EntityCount : -1;
            if (sessions == 0 && entities == 0)
            {
                Console.WriteLine("[*] 停机清理自检通过: sessions=0 entities=0");
                return 0;
            }
            Console.Error.WriteLine("[FAIL] 停机清理不完整: sessions=" + sessions + " entities=" + entities);
            return 6;
        }
    }
}
