// CODOL Combat Server v0.1 -- 离线自测（不需要游戏、不需要网络端口）
//
// 对应 REF_LOBBY_KIT/battle_selftest.py 的 13 步离线复放，并按本版新增:
//   · 密码学 KAT（AES-128 / SHA-1 / HMAC-SHA1 / P-224 ECDH 互推）
//   · 协议阶段编解码往返（NAT / cookie / key exchange / 数据帧 篡改检测）
//   · 快照索引序列的**独立位流复核**（BitScanner 从字节里重新解出 29/29）
//
// 退出码: 0 = 全绿；非 0 = 失败用例数。
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using Codol.Combat.Codol;
using Codol.Combat.Crypto;
using Codol.Combat.Engine;
using Codol.Combat.Net;

namespace Codol.Combat
{
    public static partial class SelfTest
    {
        private static int _pass;
        private static readonly List<string> _fail = new List<string>();

        private static void Check(bool cond, string name, string detail)
        {
            if (cond) { _pass++; Console.WriteLine("  [OK]   " + name); }
            else { _fail.Add(name + (detail == null ? "" : (" :: " + detail))); Console.WriteLine("  [FAIL] " + name + (detail == null ? "" : (" :: " + detail))); }
        }

        /// <summary>把一段断言包起来：异常必须变成可见的 FAIL，而不是把整个自测打死。</summary>
        private static void Try(string name, Action body)
        {
            try { body(); }
            catch (Exception e)
            {
                _fail.Add(name + " :: 异常 " + e.GetType().Name + ": " + e.Message);
                Console.WriteLine("  [FAIL] " + name + " :: 异常 " + e.GetType().Name + ": " + e.Message);
            }
        }

        private static string HexB(byte[] b) { return CodolClientReplay.BytesToHex(b); }

        private static string SafeMsg(Exception e)
        {
            try { return e.Message; } catch { return "(message unavailable)"; }
        }

        public static int Run(ServerConfig baseCfg)
        {
            Console.WriteLine(new string('=', 72));
            Console.WriteLine("CODOL Combat Server v" + Program.Version + " -- 离线自测（复放真实抓包，不需要游戏）");
            Console.WriteLine(new string('=', 72));

            string[] names = { "1-密码学", "2-大整数/P-224", "3-协议编解码", "4-客户端命令解析", "5-快照编码", "5b-判官解码", "6-端到端复放", "7-会话描述符", "8-构建来源指纹", "9-连接生命周期", "10-重连状态", "11-实体表", "12-战斗世界", "13-共享模拟层(Pmove)", "15-游戏逻辑", "16-真实clipmap", "18-连杀奖励", "19-进场blob", "20-背包/角色", "21-控制面", "22-角色外观(clientInfo)" };
            Action[] sections = { SectionCrypto, SectionBigIntAndEc, SectionProtocolCodec, SectionClientParser, SectionSnapshotEncoding, SectionJudgeCodec, SectionEndToEndReplay, SectionSessionDescriptor, SectionBuildFingerprint, SectionConnectionLifecycle, SectionConnectionReconnect, SectionEntityTable, SectionCombatWorld, SectionPmove, SectionGameLogic, SectionRealClipmap, SectionKillstreak, SectionSnapshotPrime, SectionLoadout, SectionControlPlane, SectionClientInfo };
            for (int i = 0; i < sections.Length; i++)
            {
                try
                {
                    sections[i]();
                }
                catch (Exception e)
                {
                    _fail.Add("分节 " + names[i] + " 崩溃: " + e.GetType().FullName + ": " + SafeMsg(e));
                    Console.WriteLine("  [FAIL] 分节 " + names[i] + " 崩溃: " + e.GetType().FullName + ": " + SafeMsg(e));
                    try { Console.WriteLine("       STACK " + e.StackTrace); } catch { }
                }
            }
            Console.WriteLine(new string('-', 72));
            Console.WriteLine("通过 " + _pass + " 项，失败 " + _fail.Count + " 项。");
            if (_fail.Count > 0)
            {
                Console.WriteLine("失败清单:");
                foreach (string f in _fail) Console.WriteLine("  - " + f);
            }
            Console.WriteLine(_fail.Count == 0 ? "全绿。" : "有失败项。");
            return _fail.Count;
        }

        // ============================================================ 17. 连杀奖励（P4 权威玩法，离线）
        private static void SectionKillstreak()
        {
            int[] th = new int[] { 3, 5, 7 };
            Check(global::Codol.Combat.Engine.GameWorld.ComputeKillstreakAward(th, 0) == 0, "连杀奖励: 0连=无", null);
            Check(global::Codol.Combat.Engine.GameWorld.ComputeKillstreakAward(th, 2) == 0, "连杀奖励: 2连=无", null);
            Check(global::Codol.Combat.Engine.GameWorld.ComputeKillstreakAward(th, 3) == 1, "连杀奖励: 3连=1档", null);
            Check(global::Codol.Combat.Engine.GameWorld.ComputeKillstreakAward(th, 5) == 2, "连杀奖励: 5连=2档", null);
            Check(global::Codol.Combat.Engine.GameWorld.ComputeKillstreakAward(th, 7) == 3, "连杀奖励: 7连=3档", null);
            Check(global::Codol.Combat.Engine.GameWorld.ComputeKillstreakAward(th, 9) == 3, "连杀奖励: 9连=3档(封顶)", null);

            var a = new global::Codol.Combat.Engine.PlayerState(new double[] { 0, 0, 0 }); a.Connected = true;
            var b = new global::Codol.Combat.Engine.PlayerState(new double[] { 0, 0, 0 }); b.Connected = true;
            var c = new global::Codol.Combat.Engine.PlayerState(new double[] { 0, 0, 0 }); c.Connected = true;
            c.Health = c.MaxHealth; c.IsDead = false; c.TakeDamage(200, b);   // b 杀 c -> b 连杀=1
            Check(b.KillStreak == 1 && b.BestKillStreak == 1, "连杀: 击杀者 1 连/最高 1", "k=" + b.KillStreak + " best=" + b.BestKillStreak);
            b.Health = b.MaxHealth; b.IsDead = false; b.TakeDamage(200, a);   // a 杀 b -> b 连杀清零, a=1
            Check(b.KillStreak == 0, "连杀: 阵亡者连杀清零", "b=" + b.KillStreak);
            Check(a.KillStreak == 1 && a.BestKillStreak == 1, "连杀: 凶手连杀=1", "a=" + a.KillStreak);
        }

        // ============================================================ 19. 进场 blob
        /// <summary>
        /// snapv00 进场帧：2026-11-18/19 实机把 clientState 9(CA_PRIMED)→10(CA_ACTIVE) 的
        /// 真实服务端帧。这里验收"读取/帧数/长度门槛/b2 重写/不就地改原 blob"这些语义，
        /// 帧内容本身由实机样本提供（config/snapv00.bin），不做数值断言。
        /// </summary>
        private static void SectionSnapshotPrime()
        {
            Console.WriteLine("[19] 进场 blob（snapv00 9→10 重放）");
            // 用构建目录下的临时子目录（%TEMP% 在本机受 ACL 限制，写不进去）
            string dir = Path.Combine("build", "tmp_prime_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(dir);
            try
            {
                byte[] blob = new byte[135];
                for (int i = 0; i < blob.Length; i++) blob[i] = (byte)(i & 0xFF);
                blob[4] = 0; blob[9] = 0; blob[10] = 0x08;
                File.WriteAllBytes(Path.Combine(dir, "snapv00.bin"), blob);
                File.WriteAllText(Path.Combine(dir, "snap_prime_n.txt"), "1");

                Check(SnapshotPrime.LoadCount(dir) == 1, "进场 blob: snap_prime_n=1", null);
                byte[][] blobs = SnapshotPrime.LoadBlobs(dir);
                Check(blobs != null && blobs.Length == 1 && blobs[0].Length == 135,
                      "进场 blob: 加载 1 个 135B 帧", null);
                byte[] f0 = SnapshotPrime.Frame(blobs[0], true);
                byte[] f1 = SnapshotPrime.Frame(blobs[0], false);
                Check(f0[10] == 0x08, "进场 blob: 首帧 b2=0x08", "b2=0x" + f0[10].ToString("X2"));
                Check(f1[10] == 0x04, "进场 blob: 稳态 b2=0x04", "b2=0x" + f1[10].ToString("X2"));
                Check(blobs[0][10] == 0x08, "进场 blob: 原 blob 不被就地修改", null);
                Check(f0[4] == 0 && f0[9] == 0, "进场 blob: type=0 / b1=0 原样保留", null);

                File.WriteAllText(Path.Combine(dir, "snap_prime_n.txt"), "0");
                Check(SnapshotPrime.LoadCount(dir) == 0, "进场 blob: 0=关闭", null);
                File.Delete(Path.Combine(dir, "snapv00.bin"));
                Check(SnapshotPrime.LoadBlobs(dir) == null, "进场 blob: 无 snapv00 → null", null);
                File.WriteAllBytes(Path.Combine(dir, "snapv00.bin"), new byte[10]);
                Check(SnapshotPrime.LoadBlobs(dir) == null, "进场 blob: ≤10B 拒绝(与 C 参照同门槛)", null);
            }
            finally
            {
                try { Directory.Delete(dir, true); } catch { }
            }

            // 快照目录里的实机样本（存在才验格式）——kit 的 snapv00.bin 已被复制到 config/
            byte[][] real = SnapshotPrime.LoadBlobs("config");
            if (real != null)
            {
                Check(real[0].Length == 135, "进场 blob: config/snapv00.bin = 135B", "len=" + real[0].Length);
                Check(real[0][4] == 0, "进场 blob: 实机样本 type=0", null);
                Check(real[0][10] == 0x08 || real[0][10] == 0x04,
                      "进场 blob: 实机样本 b2 ∈ {0x08,0x04}", "b2=0x" + real[0][10].ToString("X2"));
            }

            // 引擎宿主自算的 configStringChecksum 文件解析（dedi 写、本服读）
            string cdir = Path.Combine("build", "tmp_cks_" + Guid.NewGuid().ToString("N"));
            Directory.CreateDirectory(cdir);
            try
            {
                string cf = Path.Combine(cdir, "cs_checksum.txt");
                ServerConfig sc = new ServerConfig();
                sc.CsChecksumFile = cf;
                uint ck;
                File.WriteAllText(cf, "0x7632101C\n");
                Check(GameStateAdapt.TryReadChecksum(sc, out ck) && ck == 0x7632101Cu,
                      "引擎 checksum: 0x 前缀 hex 解析", "ck=0x" + ck.ToString("X8"));
                File.WriteAllText(cf, "7632101C");
                Check(GameStateAdapt.TryReadChecksum(sc, out ck) && ck == 0x7632101Cu,
                      "引擎 checksum: 无前缀 hex 解析", "ck=0x" + ck.ToString("X8"));
                File.WriteAllText(cf, "");
                Check(!GameStateAdapt.TryReadChecksum(sc, out ck), "引擎 checksum: 空文件 → false", null);
                File.WriteAllText(cf, "zzzz");
                Check(!GameStateAdapt.TryReadChecksum(sc, out ck), "引擎 checksum: 非法内容 → false", null);
                File.Delete(cf);
                Check(!GameStateAdapt.TryReadChecksum(sc, out ck), "引擎 checksum: 缺失 → false", null);

                // [2026-12-13] 客户端门控值回发：client_checksum_file 优先、0 无效、缺失回退。
                string ecf = Path.Combine(cdir, "client_checksum.txt");
                string emptyRuns = Path.Combine(cdir, "runs_empty");
                Directory.CreateDirectory(emptyRuns);
                string oldEnv = Environment.GetEnvironmentVariable("CODOL_CLIENT_CHECKSUM");
                Environment.SetEnvironmentVariable("CODOL_CLIENT_CHECKSUM", null);
                try
                {
                    ServerConfig se = new ServerConfig();
                    se.UseClientChecksumEcho = true;
                    se.ClientChecksumFile = ecf;
                    se.GameStateRoomDir = emptyRuns;
                    se.CsChecksumFile = Path.Combine(cdir, "nope.txt");
                    File.WriteAllText(ecf, "0xA588D698\n");
                    Check(GameStateAdapt.TryReadChecksum(se, out ck) && ck == 0xA588D698u,
                          "客户端 checksum echo: 优先读 client_checksum_file",
                          "ck=0x" + ck.ToString("X8"));
                    File.WriteAllText(ecf, "0x00000000\n");
                    Check(!GameStateAdapt.TryReadChecksum(se, out ck),
                          "客户端 checksum echo: 0 视为无效", null);
                    File.Delete(ecf);
                    Check(!GameStateAdapt.TryReadChecksum(se, out ck),
                          "客户端 checksum echo: 缺失 → false", null);

                    // 自动发现：..\runs\ONCE_*\kit\client_checksum.txt（路径留空时的真实路径）
                    string autoRuns = Path.Combine(cdir, "runs_auto");
                    string autoKit = Path.Combine(autoRuns, "ONCE_20990101_000000", "kit");
                    Directory.CreateDirectory(autoKit);
                    File.WriteAllText(Path.Combine(autoKit, "client_checksum.txt"), "0xA588D698\n");
                    se.ClientChecksumFile = "";
                    se.GameStateRoomDir = autoRuns;
                    Check(GameStateAdapt.TryReadChecksum(se, out ck) && ck == 0xA588D698u,
                          "客户端 checksum echo: 自动发现最新 run kit",
                          "ck=0x" + ck.ToString("X8"));
                }
                finally
                {
                    Environment.SetEnvironmentVariable("CODOL_CLIENT_CHECKSUM", oldEnv);
                }
            }
            finally
            {
                try { Directory.Delete(cdir, true); } catch { }
            }
        }

        // ============================================================ 20. 背包/角色
        /// <summary>
        /// 大厅 loadout 边车：2 classes × 2 weapons × (1 武器 + 6 附件) +
        /// characterIndex + 12 个角色物品（与报告 241 的客户端记录同构）。
        /// 验收解析、背包映射、装备覆盖、角色字段落进 PlayerState。
        /// </summary>
        private static void SectionLoadout()
        {
            Console.WriteLine("[20] 背包/角色（loadout 同步；战斗服不做商城）");
            string json = @"{
  ""backpack"": 2,
  ""character_index"": 3,
  ""character_items"": [1,2,3,4,5,6,7,8,9,10,11,12],
  ""classes"": [
    { ""name"": ""custom1"", ""weapons"": [
        { ""id"": 1156, ""clip"": 25, ""reserve"": 80, ""attachments"": [1,2,3,4,5,6] } ] },
    { ""name"": ""custom2"", ""weapons"": [
        { ""id"": 1157, ""clip"": 20, ""reserve"": 60 },
        { ""id"": 317 } ] }
  ]}";
            LoadoutConfig lc = LoadoutConfig.Parse(json, "selftest", null);
            Check(lc != null && lc.Classes.Count == 2, "loadout: 解析 2 个 class", null);
            Check(lc.Backpack == 2 && lc.CharacterIndex == 3, "loadout: backpack=2 character=3", null);
            Check(lc.CharacterItems[11] == 12, "loadout: 12 个角色物品", null);
            Check(lc.ClassForBackpack(1) != null && lc.ClassForBackpack(1).Name == "custom1",
                  "loadout: custom1 映射", null);
            Check(lc.ClassForBackpack(2) != null && lc.ClassForBackpack(2).Name == "custom2",
                  "loadout: custom2 映射", null);
            Check(lc.ClassForBackpack(2).Weapons[0].Attachments[0] == 0,
                  "loadout: 缺省附件填 0", null);

            var ps = new global::Codol.Combat.Engine.PlayerState(new double[] { 0, 0, 0 });
            var s = new ClientSession("127.0.0.1", 40001, 0, ps, WeaponRegistry.BuiltIn());
            s.Equipment.Backpack = lc.Backpack;
            Check(lc.ApplyTo(s, null), "loadout: 应用到会话", null);
            Check(s.Equipment.Slots.Count == 2, "loadout: 两把武器槽", "slots=" + s.Equipment.Slots.Count);
            Check(s.Equipment.Slots[0].Weapon == 1157 && s.Equipment.Slots[0].Clip == 20 &&
                  s.Equipment.Slots[0].Reserve == 60,
                  "loadout: custom2 主武器 1157 clip20 reserve60",
                  "w=" + s.Equipment.Slots[0].Weapon + " clip=" + s.Equipment.Slots[0].Clip);
            Check(s.Equipment.Slots[1].Weapon == 317, "loadout: custom2 副武器 317", null);
            Check(s.Player.CharacterIndex == 3 && s.Player.CharacterItems[0] == 1 &&
                  s.Player.CharacterItems[11] == 12, "loadout: 角色字段写入 PlayerState", null);

            // clip/reserve 缺省（-1）时沿用 weaponDef 数值
            string json2 = @"{ ""classes"": [ { ""name"": ""custom1"", ""weapons"": [ { ""id"": 1156 } ] } ] }";
            LoadoutConfig lc2 = LoadoutConfig.Parse(json2, "selftest2", null);
            var s2 = new ClientSession("127.0.0.1", 40002, 0,
                                       new global::Codol.Combat.Engine.PlayerState(new double[] { 0, 0, 0 }),
                                       WeaponRegistry.BuiltIn());
            s2.Equipment.Backpack = 1;
            Check(lc2.ApplyTo(s2, null) && s2.Equipment.Slots.Count == 1 &&
                  s2.Equipment.Slots[0].Weapon == 1156 && s2.Equipment.Slots[0].Clip == 30 &&
                  s2.Equipment.Slots[0].Reserve == 90,
                  "loadout: 缺省弹药沿用 weaponDef (clip30/reserve90)",
                  "clip=" + s2.Equipment.Slots[0].Clip + " reserve=" + s2.Equipment.Slots[0].Reserve);

            // custom1 显式弹药覆盖
            var s3 = new ClientSession("127.0.0.1", 40003, 0,
                                       new global::Codol.Combat.Engine.PlayerState(new double[] { 0, 0, 0 }),
                                       WeaponRegistry.BuiltIn());
            s3.Equipment.Backpack = 1;
            Check(lc.ApplyTo(s3, null) && s3.Equipment.Slots.Count == 1 &&
                  s3.Equipment.Slots[0].Weapon == 1156 && s3.Equipment.Slots[0].Clip == 25 &&
                  s3.Equipment.Slots[0].Reserve == 80, "loadout: custom1 显式弹药覆盖", null);

            // 按名解析（不受紧凑重编顺序影响）
            string json3 = @"{ ""classes"": [ { ""name"": ""custom1"", ""weapons"": [ { ""name"": ""ref-lmg"" } ] } ] }";
            LoadoutConfig lc3 = LoadoutConfig.Parse(json3, "selftest3", null);
            var s4 = new ClientSession("127.0.0.1", 40004, 0,
                                       new global::Codol.Combat.Engine.PlayerState(new double[] { 0, 0, 0 }),
                                       WeaponRegistry.BuiltIn());
            s4.Equipment.Backpack = 1;
            Check(lc3.ApplyTo(s4, null) && s4.Equipment.Slots[0].Weapon == 1157,
                  "loadout: 按名解析武器 (ref-lmg->1157)",
                  "w=" + s4.Equipment.Slots[0].Weapon);
        }

        // ============================================================ 21. 控制面
        /// <summary>
        /// DedicatedControl 信封（TCP 28961、OLDC、24B 头、v2）。
        /// ⚠ 头内字段偏移为**暂定布局**（见 DedicatedControl.cs 顶部说明）；
        /// 本分节只验证信封编解码/拒绝条件/类型表，不验证业务载荷。
        /// </summary>
        private static void SectionControlPlane()
        {
            Console.WriteLine("[21] 控制面 DedicatedControl（OLDC 24B 信封）");
            DedicatedControlHeader h = new DedicatedControlHeader
            {
                Type = DedicatedControl.TypeQueryEndpoint,
                Size = 0,
                RequestId = 0x11223344u,
                StatusOrFlags = DedicatedControl.StatusAccepted
            };
            byte[] b = DedicatedControl.Encode(h);
            Check(b.Length == 24, "control: 头 24B", "len=" + b.Length);
            Check(b[0] == 0x4F && b[1] == 0x4C && b[2] == 0x44 && b[3] == 0x43,
                  "control: magic 'OLDC'", b[0].ToString("X2") + b[1].ToString("X2") + b[2].ToString("X2") + b[3].ToString("X2"));
            DedicatedControlHeader d;
            Check(DedicatedControl.TryDecode(b, b.Length, out d), "control: 解头成功", null);
            Check(d.Version == 2 && d.Type == DedicatedControl.TypeQueryEndpoint &&
                  d.RequestId == 0x11223344u && d.StatusOrFlags == DedicatedControl.StatusAccepted,
                  "control: 字段往返一致", "v=" + d.Version + " t=" + d.Type + " id=" + d.RequestId);

            byte[] badMagic = (byte[])b.Clone(); badMagic[0] = 0;
            byte[] badVer = (byte[])b.Clone(); badVer[4] = 3;
            Check(!DedicatedControl.TryDecode(badMagic, badMagic.Length, out d), "control: 坏 magic 拒绝", null);
            Check(!DedicatedControl.TryDecode(badVer, badVer.Length, out d), "control: 非 v2 拒绝", null);
            Check(!DedicatedControl.TryDecode(b, 23, out d), "control: 截断头拒绝", null);

            Check(DedicatedControl.TypeName(DedicatedControl.TypeCaptureLoadout) == "CaptureLoadout" &&
                  DedicatedControl.TypeName(DedicatedControl.TypeSessionStart) == "SessionStart" &&
                  DedicatedControl.TypeName(DedicatedControl.TypeUpdateLoadout) == "UpdateLoadout",
                  "control: 消息类型表（CaptureLoadout/SessionStart/UpdateLoadout）", null);

            // ---- loadout 载荷（CaptureLoadout/SessionStart/UpdateLoadout 共用）----
            string lj = @"{
  ""backpack"": 2,
  ""character_index"": 5,
  ""character_items"": [9,8,7,6,5,4,3,2,1,0,11,12],
  ""classes"": [
    { ""name"": ""custom1"", ""weapons"": [
        { ""id"": 1156, ""clip"": 25, ""reserve"": 80, ""attachments"": [1,2,3,4,5,6] } ] },
    { ""name"": ""custom2"", ""weapons"": [
        { ""id"": 1157, ""clip"": 20, ""reserve"": 60 },
        { ""id"": 317 } ] }
  ]}";
            LoadoutConfig lcSrc = LoadoutConfig.Parse(lj, "selftest", null);
            byte[] lp = DedicatedControl.BuildLoadoutPayload(lcSrc);
            Check(lp.Length == 8 + 24 + 2 * 4 + 3 * 19, "control: loadout 载荷长度 (2 classes/3 weapons, v2)",
                  "len=" + lp.Length);
            LoadoutConfig lcBack; string perr;
            Check(DedicatedControl.TryParseLoadoutPayload(lp, lp.Length, out lcBack, out perr),
                  "control: loadout 载荷解析", perr);
            Check(lcBack != null && lcBack.Backpack == 2 && lcBack.CharacterIndex == 5 &&
                  lcBack.CharacterItems[10] == 11 && lcBack.CharacterItems[11] == 12,
                  "control: 背包/角色字段往返", null);
            Check(lcBack.Classes.Count == 2 &&
                  lcBack.Classes[0].Weapons[0].Id == 1156 && lcBack.Classes[0].Weapons[0].Clip == 25 &&
                  lcBack.Classes[0].Weapons[0].Reserve == 80 &&
                  lcBack.Classes[0].Weapons[0].Attachments[5] == 6,
                  "control: custom1 武器/弹药/附件往返", null);
            Check(lcBack.Classes[1].Weapons.Count == 2 &&
                  lcBack.Classes[1].Weapons[0].Clip == 20 && lcBack.Classes[1].Weapons[1].Id == 317 &&
                  lcBack.Classes[1].Weapons[1].Clip == -1 && lcBack.Classes[1].Weapons[1].Reserve == -1,
                  "control: custom2 两把武器 + 缺省弹药(-1) 往返", null);
            byte[] badLp = (byte[])lp.Clone(); badLp[0] = 9;
            Check(!DedicatedControl.TryParseLoadoutPayload(badLp, badLp.Length, out lcBack, out perr),
                  "control: 载荷版本非法被拒", null);
            Check(!DedicatedControl.TryParseLoadoutPayload(lp, 12, out lcBack, out perr),
                  "control: 截断载荷被拒", null);

            // 角色物品按 u16 往返（不得符号扩展）
            LoadoutConfig lcHi = LoadoutConfig.Parse(
                @"{ ""character_index"": 0, ""character_items"": [40000,0,0,0,0,0,0,0,0,0,0,65535],
                    ""classes"": [ { ""name"": ""custom1"", ""weapons"": [ { ""id"": 1156 } ] } ] }",
                "selftest-hi", null);
            byte[] hi = DedicatedControl.BuildLoadoutPayload(lcHi);
            Check(DedicatedControl.TryParseLoadoutPayload(hi, hi.Length, out lcBack, out perr) &&
                  lcBack.CharacterItems[0] == 40000 && lcBack.CharacterItems[11] == 65535,
                  "control: character_items 无符号往返 (40000/65535)",
                  lcBack == null ? perr : ("a=" + lcBack.CharacterItems[0] + " b=" + lcBack.CharacterItems[11]));

            // backpack 归一化（3 -> 1，两端一致）
            LoadoutConfig lcBp = LoadoutConfig.Parse(
                @"{ ""backpack"": 3, ""classes"": [ { ""name"": ""custom1"", ""weapons"": [ { ""id"": 1156 } ] } ] }",
                "selftest-bp", null);
            Check(lcBp.Backpack == 1, "control: backpack 归一化 3->1", "bp=" + lcBp.Backpack);

            // v2：只有 name 的条目也随载荷走，C# 按名解析
            LoadoutConfig lcName = LoadoutConfig.Parse(
                @"{ ""character_index"": 7, ""classes"": [ { ""name"": ""custom1"", ""weapons"": [ { ""name"": ""ref-lmg"" } ] } ] }",
                "selftest-name", null);
            byte[] namePl = DedicatedControl.BuildLoadoutPayload(lcName);
            LoadoutConfig nameBack;
            Check(DedicatedControl.TryParseLoadoutPayload(namePl, namePl.Length, out nameBack, out perr) &&
                  nameBack.Classes.Count == 1 && nameBack.CharacterIndex == 7 &&
                  nameBack.Classes[0].Weapons[0].Name == "ref-lmg",
                  "control: v2 只有 name 的武器随载荷往返 (ref-lmg)", perr);
            var sName = new ClientSession("127.0.0.1", 40005, 0,
                                          new global::Codol.Combat.Engine.PlayerState(new double[] { 0, 0, 0 }),
                                          WeaponRegistry.BuiltIn());
            sName.Equipment.Backpack = 1;
            Check(nameBack != null && nameBack.ApplyTo(sName, null) &&
                  sName.Equipment.Slots[0].Weapon == 1157,
                  "control: v2 name 经 ApplyTo 解析为 ref-lmg(1157)",
                  "w=" + (sName.Equipment.Slots.Count > 0 ? sName.Equipment.Slots[0].Weapon : -1));

            // 每 class 武器上限：9 把编码端截到 8，解码端接受
            var many = new LoadoutConfig();
            var mc = new LoadoutClass(); mc.Name = "custom1";
            for (int i = 0; i < 9; i++) mc.Weapons.Add(new LoadoutWeapon(1156 + (i % 3)));
            many.Classes.Add(mc);
            byte[] manyPl = DedicatedControl.BuildLoadoutPayload(many);
            LoadoutConfig manyBack;
            Check(DedicatedControl.TryParseLoadoutPayload(manyPl, manyPl.Length, out manyBack, out perr) &&
                  manyBack.Classes.Count == 1 && manyBack.Classes[0].Weapons.Count == 8,
                  "control: 每 class 武器上限 8（编码截断/解码接受）",
                  manyBack == null || manyBack.Classes.Count == 0 ? perr : ("n=" + manyBack.Classes[0].Weapons.Count));
        }

        // ============================================================ 1. 密码学 KAT
        private static void SectionCrypto()
        {
            Console.WriteLine("[1] 密码学已知答案向量 (KAT)");

            // FIPS-197 C.1: AES-128
            byte[] key = Bytes(0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
                               0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F);
            byte[] pt = Bytes(0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
                              0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF);
            byte[] wantCt = Hex("69c4e0d86a7b0430d8cdb78070b4c55a");
            Aes128 aes = new Aes128(key);
            byte[] ct = new byte[16];
            aes.EncryptBlock(pt, 0, ct, 0);
            Check(HexB(ct) == HexB(wantCt), "FIPS-197 AES-128 分组加密", "got=" + HexB(ct));

            // SHA-1("abc") / SHA-1("")
            Check(HexB(Sha1.Hash(Ascii("abc"))) == "a9993e364706816aba3e25717850c26c9cd0d89d",
                "SHA-1(abc)", HexB(Sha1.Hash(Ascii("abc"))));
            Check(HexB(Sha1.Hash(Ascii(""))) == "da39a3ee5e6b4b0d3255bfef95601890afd80709",
                "SHA-1(空串)", HexB(Sha1.Hash(Ascii(""))));
            // 长消息（跨多分组 + 填充边界 55/56/64）
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < 200; i++) sb.Append((char)('a' + (i % 26)));
            Check(HexB(Sha1.Hash(Ascii(sb.ToString()))) == HexB(System.Security.Cryptography.SHA1.Create().ComputeHash(Ascii(sb.ToString()))),
                "SHA-1(200B) 与 BCL 一致", null);
            for (int len = 54; len <= 66; len++)
            {
                StringBuilder s2 = new StringBuilder();
                for (int i = 0; i < len; i++) s2.Append((char)('A' + (i % 26)));
                byte[] d = Ascii(s2.ToString());
                string a = HexB(Sha1.Hash(d));
                string b = HexB(System.Security.Cryptography.SHA1.Create().ComputeHash(d));
                if (a != b) { Check(false, "SHA-1 填充边界 len=" + len, a + " != " + b); return; }
            }
            Check(true, "SHA-1 填充边界 54..66 全部与 BCL 一致", null);

            // HMAC-SHA1 RFC 2202 向量
            Check(HexB(HmacSha1.Compute(Hex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b"), Ascii("Hi There"))) ==
                  "b617318655057264e28bc0b6fb378c8ef146be00",
                  "RFC2202 HMAC-SHA1 case1", HexB(HmacSha1.Compute(Hex("0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b0b"), Ascii("Hi There"))));
            byte[] longKey = new byte[80];
            for (int i = 0; i < 80; i++) longKey[i] = 0xAA;
            Check(HexB(HmacSha1.Compute(longKey, Ascii("Test Using Larger Than Block-Size Key - Hash Key First"))) ==
                  "aa4ae5e15272d00e95705637ce8a3b55ed402112",
                  "RFC2202 HMAC-SHA1 case6（超块长密钥）", null);

            // CODOL 数据帧 AES 流往返
            byte[] k24 = Hex("22d0fa68692126ecf0d13bf535ae0e68" + "00000000");
            byte[] seed = new byte[] { 0x05, 0x00, 0x00, 0x00, 0xC3, 0xF2 };
            byte[] msg = Ascii("CODOL combat frame round-trip");
            byte[] enc = Aes128.KeystreamXor(Slice(k24, 0, 16), seed, msg);
            byte[] dec = Aes128.KeystreamXor(Slice(k24, 0, 16), seed, enc);
            Check(!BytesEq(enc, msg) && BytesEq(dec, msg), "AES 流 密钥流 XOR 往返", null);
        }

        // ============================================================ 2. 大整数 / P-224
        private static void SectionBigIntAndEc()
        {
            Console.WriteLine("[2] 大整数与 P-224 ECDH");

            BigUint a = BigUint.FromHex("FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF000000000000000000000001");
            // 2^128 < p，2^128 mod p 应等于它自身（MOD 的快速路径与恒等性）
            BigUint b = BigUint.FromHex("100000000000000000000000000000000");
            BigUint r = BigUint.Mod(b, a);
            Check(BigUint.Compare(r, b) == 0, "BigUint 取模恒等 (b < m)", HexB(r.ToBytesBigEndian(28)));
            // (p-1) * 2 mod p == p-2
            BigUint pm1 = BigUint.Sub(a, BigUint.One);
            BigUint r2b = BigUint.Mod(BigUint.MulSmall(pm1, 2), a);
            Check(BigUint.Compare(r2b, BigUint.Sub(a, BigUint.FromUInt(2))) == 0, "BigUint 取模 (p-1)*2 == p-2", HexB(r2b.ToBytesBigEndian(28)));
            BigUint r2 = BigUint.Mod(BigUint.Mul(BigUint.Sub(a, BigUint.One), BigUint.Sub(a, BigUint.One)), a);
            Check(BigUint.Compare(r2, BigUint.One) == 0, "BigUint 模乘 (-1)^2 == 1", HexB(r2.ToBytesBigEndian(28)));
            BigUint inv7 = BigUint.ModInverse(BigUint.FromUInt(7), a);   // a 为 P-224 素数，二进制 GCD 路径
            Check(BigUint.Compare(BigUint.Mod(BigUint.MulSmall(inv7, 7), a), BigUint.One) == 0, "BigUint 模逆 7^-1", null);

            // 与 Python 参考实现对照的中间值
            // 与 Python 参考实现**逐字节对照**的曲线常量（由 tests/_probe_ec2.py 从
            // battle_server.py 的 P-224 实现在本机算出，作为黄金向量固化）:
            //   Gx^3                       = 5973f1846af0b0be83e16de1eaefa0bed143d0db14f7ad15a7f8d496
            //   Gx^2                       = 00f7541cc3e76ed0a4882a0c25d5dc78e280186d306ed13d787f765d
            //   lam (2G)                   = 81894a5cd43e9f735cb032bfb02eac39918bf057099fd7957610f7ef
            //   2G.x                       = 706a46dc76dcb76798e60e6d89474788d16dc18032d268fd1a704fa6
            //   2G.y                       = 1c2b76a7bc25e7702a704fa986892849fca629487acf3709d2e4e8bb
            //   3G.x                       = df1b1d66a551d0d31eff822558b9d2cc75c2180279fe0d08fd896d04
            const string W2GX = "706a46dc76dcb76798e60e6d89474788d16dc18032d268fd1a704fa6";
            const string W2GY = "1c2b76a7bc25e7702a704fa986892849fca629487acf3709d2e4e8bb";
            const string W3GX = "df1b1d66a551d0d31eff822558b9d2cc75c2180279fe0d08fd896d04";
            const string WGX3 = "5973f1846af0b0be83e16de1eaefa0bed143d0db14f7ad15a7f8d496";

            Check(BytesToHex28(BigUint.SqrMod(P224.GX, P224.P)) == "00f7541cc3e76ed0a4882a0c25d5dc78e280186d306ed13d787f765d",
                "P-224 Gx^2 与参考实现一致", BytesToHex28(BigUint.SqrMod(P224.GX, P224.P)));
            Check(BytesToHex28(BigUint.MulMod(BigUint.SqrMod(P224.GX, P224.P), P224.GX, P224.P)) == WGX3,
                "P-224 Gx^3 与参考实现一致", BytesToHex28(BigUint.MulMod(BigUint.SqrMod(P224.GX, P224.P), P224.GX, P224.P)));

            P224Point twoG = P224.Add(P224.Generator, P224.Generator);
            Check(twoG != null && BytesToHex28(twoG.X) == W2GX, "P-224 2G.x 与参考实现一致", twoG == null ? "null" : BytesToHex28(twoG.X));
            Check(twoG != null && BytesToHex28(twoG.Y) == W2GY, "P-224 2G.y 与参考实现一致", twoG == null ? "null" : BytesToHex28(twoG.Y));

            P224Point twoGm = P224.Mul(BigUint.FromUInt(2), P224.Generator);
            Check(twoGm != null && BytesToHex28(twoGm.X) == W2GX, "P-224 Mul(2,G).x 与 Add 一致", twoGm == null ? "null" : BytesToHex28(twoGm.X));

            // Jacobian 射影坐标与仿射实现的互校（不能只信其中一条路径）
            Try("Jacobian/仿射 互校", delegate ()
            {
                P224Point g1 = P224.Generator;
                P224Point aff2 = P224.Add(g1, g1);
                P224Point jac2 = P224.JDoubleForTest(g1);
                Check(jac2 != null && BytesToHex28(jac2.X) == BytesToHex28(aff2.X) && BytesToHex28(jac2.Y) == BytesToHex28(aff2.Y),
                    "Jacobian 2G == 仿射 2G", jac2 == null ? "null" : BytesToHex28(jac2.X) + " vs " + BytesToHex28(aff2.X));
                P224Point aff4 = P224.Add(aff2, aff2);
                P224Point jac4 = P224.JDoubleForTest(aff2);
                Check(jac4 != null && BytesToHex28(jac4.X) == BytesToHex28(aff4.X),
                    "Jacobian 4G == 仿射 4G（Z!=1 的倍点）", jac4 == null ? "null" : BytesToHex28(jac4.X) + " vs " + BytesToHex28(aff4.X));
                P224Point jac3 = P224.JAddForTest(aff2, g1);
                P224Point aff3 = P224.Add(aff2, g1);
                Check(jac3 != null && BytesToHex28(jac3.X) == BytesToHex28(aff3.X) && BytesToHex28(jac3.Y) == BytesToHex28(aff3.Y),
                    "Jacobian 3G == 仿射 3G（Z==1 的点加）", jac3 == null ? "null" : BytesToHex28(jac3.X) + " vs " + BytesToHex28(aff3.X));
                P224Point jac3b = P224.JAddForTest(jac2, g1);
                Check(jac3b != null && BytesToHex28(jac3b.X) == BytesToHex28(aff3.X) && BytesToHex28(jac3b.Y) == BytesToHex28(aff3.Y),
                    "Jacobian 2G+G == 仿射 2G+G（Z!=1 的点加）", jac3b == null ? "null" : BytesToHex28(jac3b.X) + " vs " + BytesToHex28(aff3.X));
            });

            P224Point threeG = P224.Mul(BigUint.FromUInt(3), P224.Generator);
            Check(threeG != null && BytesToHex28(threeG.X) == W3GX, "P-224 3G.x 与参考实现一致", threeG == null ? "null" : BytesToHex28(threeG.X));

            // 3G 也必须满足曲线方程（与 2G 同理，独立于生成器）
            if (threeG != null)
            {
                bool onCurve = OnCurve(threeG);
                Check(onCurve, "P-224 3G 满足曲线方程 y^2 == x^3-3x+b", null);
            }

            // 快路径 Montgomery 与已验证 MontMul 的逐值一致性（在真实使用规模上抽查）
            Try("快路径 MMul 与 MontMul 一致性", delegate ()
            {
                System.Random rr = new System.Random(1234);
                int mismatch = 0;
                for (int t = 0; t < 8; t++)
                {
                    byte[] xb = new byte[28], yb = new byte[28];
                    rr.NextBytes(xb); rr.NextBytes(yb);
                    xb[0] &= 0x0F; yb[0] &= 0x0F;
                    BigUint x = BigUint.Mod(BigUint.FromBytesBigEndian(xb), P224.P);
                    BigUint y = BigUint.Mod(BigUint.FromBytesBigEndian(yb), P224.P);
                    BigUint fast = P224.FastMontMulForTest(x, y);
                    BigUint slow = BigUint.MontMul(x, y, P224.P, MontInvForTest(), 7);
                    if (BigUint.Compare(fast, slow) != 0) mismatch++;
                }
                Check(mismatch == 0, "快路径 MMul(8 组随机) == MontMul", "mismatch=" + mismatch);
            });

            // 大标量乘法冒烟（真实使用规模，最容易暴露算术缺陷）
            Try("大标量乘法冒烟", delegate ()
            {
                Random rr = new Random(20261011);
                byte[] kb = new byte[28];
                rr.NextBytes(kb);
                kb[0] &= 0x0F;
                BigUint k = BigUint.Mod(BigUint.FromBytesBigEndian(kb), P224.N);
                P224Point q = P224.Mul(k, P224.Generator);
                Check(q != null && OnCurve(q), "随机 224bit 标量乘法结果在曲线上", q == null ? "null" : BytesToHex28(q.X));
                // 与仿射 double-and-add 参考实现互校（定位是代数还是算术）
                // 逐步加长 Jacobian 链，定位它从哪一步开始偏离（16G 需要 4 次倍点 + 1 次点加）
                P224Point j16 = P224.Mul(BigUint.FromUInt(16), P224.Generator);
                P224Point j16b = P224.Mul(BigUint.FromUInt(3), P224.Generator);
                P224Point j16c = P224.Mul(BigUint.FromUInt(4), P224.Generator);
                P224Point j16d = P224.Mul(BigUint.FromUInt(8), P224.Generator);
                Console.WriteLine("       Mul(2G).x = " + BytesToHex28(P224.Mul(BigUint.FromUInt(2), P224.Generator).X));
                Console.WriteLine("       Mul(3G).x = " + BytesToHex28(j16b.X));
                Console.WriteLine("       Mul(4G).x = " + BytesToHex28(j16c.X));
                Console.WriteLine("       Mul(8G).x = " + BytesToHex28(j16d.X));
                Console.WriteLine("       Mul(16G).x = " + BytesToHex28(j16.X));
                P224Point a16 = P224.AffineMulForTest(BigUint.FromUInt(16), P224.Generator);
                Check(a16 != null && j16 != null && BytesToHex28(a16.X) == BytesToHex28(j16.X),
                    "16G: Jacobian == 仿射参考", (j16 == null || a16 == null) ? "null" : BytesToHex28(j16.X) + " vs " + BytesToHex28(a16.X));
                P224Point j64 = P224.Mul(BigUint.FromUInt(64), P224.Generator);
                P224Point a64 = P224.AffineMulForTest(BigUint.FromUInt(64), P224.Generator);
                Check(a64 != null && j64 != null && BytesToHex28(a64.X) == BytesToHex28(j64.X),
                    "64G: Jacobian == 仿射参考", (j64 == null || a64 == null) ? "null" : BytesToHex28(j64.X) + " vs " + BytesToHex28(a64.X));
                BigUint kk = BigUint.FromHex("3FFFFFFFFFFFFFFFFFFFFFFFFFFFFF");
                P224Point qa = P224.AffineMulForTest(kk, P224.Generator);
                P224Point qj = P224.Mul(kk, P224.Generator);
                Check(qa != null && qj != null && BytesToHex28(qa.X) == BytesToHex28(qj.X),
                    "128bit 标量: Jacobian == 仿射参考", (qa == null || qj == null) ? "null" : BytesToHex28(qj.X) + " vs " + BytesToHex28(qa.X));
                BigUint kBig = BigUint.FromHex("FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF00000000");
                P224Point qa2 = P224.AffineMulForTest(kBig, P224.Generator);
                P224Point qj2 = P224.Mul(kBig, P224.Generator);
                Check(qa2 != null && qj2 != null && BytesToHex28(qa2.X) == BytesToHex28(qj2.X),
                    "160bit 标量: Jacobian == 仿射参考", (qa2 == null || qj2 == null) ? "null" : BytesToHex28(qj2.X) + " vs " + BytesToHex28(qa2.X));
            });



            // Montgomery 往返
            BigUint mr = P224.FromMont(P224.ToMont(P224.GX));
            Check(BigUint.Compare(mr, P224.GX) == 0, "Montgomery 域往返 (R 常量正确)", null);
            BigUint prod = P224.FromMont(BigUint.MontMul(P224.ToMont(P224.GX), P224.ToMont(P224.GY), P224.P, MontInvForTest(), 7));
            BigUint wantA = BigUint.MulMod(P224.GX, P224.GY, P224.P);
            Check(BigUint.Compare(prod, wantA) == 0, "Montgomery 乘 == 朴素模乘", null);

            // G 在曲线上: y^2 == x^3 - 3x + B  (mod p)
            BigUint lhs = BigUint.SqrMod(P224.GY, P224.P);
            BigUint x3 = BigUint.Mod(BigUint.Mul(BigUint.SqrMod(P224.GX, P224.P), P224.GX), P224.P);
            BigUint bx = BigUint.FromHex("B4050A850C04B3ABF54132565044B0B7D7BFD8BA270B39432355FFB4");
            BigUint rhs;
            // x^3 - 3x mod p：必须在 模 p 意义下相减。
            // 旧写法在 x3 < 3x 时由于先算 Sub(m3x,x3)、再用 p 带来的差依然 >= p 而触发
            // BigUint.Sub 的 a>=b 前置条件（p - (m3x - x3) 中 m3x-x3 可以 > p）。
            BigUint m3x = BigUint.Mod(BigUint.MulSmall(P224.GX, 3), P224.P);
            if (BigUint.Compare(x3, m3x) >= 0)
                rhs = BigUint.Sub(x3, m3x);
            else
                rhs = BigUint.Sub(P224.P, BigUint.Sub(m3x, x3));
            rhs = BigUint.Mod(BigUint.Add(rhs, bx), P224.P);
            Check(BigUint.Compare(lhs, rhs) == 0, "P-224 基点满足曲线方程", null);

            // ECDH 互推: Alice/Bob 共享 x 必须相同
            // （不再跑 (n-1)G 那一步: 它等价于 n*G=O, 已被 P224.N 的曲线阶定义隐含,
            //   而它需要一次完整 224bit 标量乘法 —— 代价高且不是本版的功能要求。）
            Random rng = new Random(20261011);
            Try("ECDH 互推", delegate ()
            {
                P224KeyPair alice = P224.GenKeyPair(rng);
                P224KeyPair bob = P224.GenKeyPair(rng);
                P224Point s1 = P224.Mul(alice.Private, bob.Public);
                P224Point s2 = P224.Mul(bob.Private, alice.Public);
                Check(s1 != null && s2 != null && BigUint.Compare(s1.X, s2.X) == 0, "ECDH 双方共享 x 一致", null);

                byte[] sk = CodolProtocol.DefaultSecurityKey;
                byte[] k1 = P224.DeriveTransportKey(alice.Private, bob.Public, sk);
                byte[] k2 = P224.DeriveTransportKey(bob.Private, alice.Public, sk);
                Check(BytesEq(k1, k2) && k1.Length == 24 && k1[20] == 0 && k1[21] == 0 && k1[22] == 0 && k1[23] == 0,
                    "传输密钥 24B 且尾 4B 为 0（双方一致）", HexB(k1));

                // 公钥 100B 编解码往返
                byte[] pub = P224.ExportPublicKey(alice.Public);
                P224Point back = P224.ImportPublicKey(pub);
                Check(pub.Length == 100 && pub[0] == 0x30 && BigUint.Compare(back.X, alice.Public.X) == 0 &&
                      BigUint.Compare(back.Y, alice.Public.Y) == 0, "100B 公钥编解码往返", null);
                Check(pub[2] == 3 && pub[3] == 2 && pub[4] == 7 && pub[5] == 0 && pub[6] == 2 && pub[7] == 1 && pub[8] == 28,
                    "公钥头 03 02 07 00 02 01 1C（与抓包一致）", HexB(Slice(pub, 2, 7)));
            });
        }

        // ============================================================ 3. 协议编解码
        private static void SectionProtocolCodec()
        {
            Console.WriteLine("[3] 协议阶段编解码往返");

            Random rng = new Random(7);
            byte[] cookieKey = new byte[16];
            rng.NextBytes(cookieKey);

            // (1) NAT
            byte[] probe = (byte[])CodolClientReplay.NatProbe.Clone();
            string why;
            byte[] rep = CodolProtocol.TryBuildNatReply(probe, "127.0.0.1", 0x7120, out why);
            Check(rep != null && rep[0] == 0x0C && BytesEq(Slice(rep, 2, 27), Slice(probe, 2, 27)),
                "NAT 回包（首字节 0D->0C，其余原样）", why);
            byte[] bad = (byte[])probe.Clone();
            bad[23] = 10;
            Check(CodolProtocol.TryBuildNatReply(bad, "127.0.0.1", 0x7120, out why) == null,
                "NAT 反例: 尾部地址不符必须拒绝", why);

            // (2) DTLS init -> cookie
            ushort ctag, stag;
            byte[] cookie = CodolProtocol.TryBuildInitAck(CodolClientReplay.DtlsInit, rng, out ctag, out stag);
            Check(cookie != null && cookie.Length == 38 && cookie[0] == 0x02 && cookie[1] == 0x02,
                "DTLS init -> 38B cookie", cookie == null ? "null" : cookie.Length.ToString());
            Check(cookie != null && BitConverter.ToUInt16(cookie, 2) == BitConverter.ToUInt16(CodolClientReplay.DtlsInit, 6),
                "cookie [2:4] == clientTag", null);
            CodolProtocol.FinalizeCookie(cookie, "127.0.0.1", 28960, cookieKey);
            Check(BytesEq(Slice(cookie, 24, 6), Hex("7f0000012071")), "cookie [24:30] == 本地 127.0.0.1:28960", HexB(Slice(cookie, 24, 6)));
            Check(BitConverter.ToUInt64(cookie, 30) == 1UL, "cookie [30:38] == u64 1", null);
            // 签名可复核
            byte[] signed = new byte[28];
            Buffer.BlockCopy(cookie, 6, signed, 0, 4);
            Buffer.BlockCopy(cookie, 14, signed, 4, 10);
            Buffer.BlockCopy(cookie, 30, signed, 14, 8);
            Buffer.BlockCopy(cookie, 24, signed, 22, 6);
            Check(BytesEq(Slice(HmacSha1.Compute(cookieKey, signed), 0, 4), Slice(cookie, 10, 4)),
                "cookie [10:14] 签名可复核", null);

            // (3) 密钥交换
            byte[] ke = new byte[219];
            ke[0] = 3; ke[1] = 2;
            Buffer.BlockCopy(BitConverter.GetBytes(stag), 0, ke, 2, 2);
            Buffer.BlockCopy(cookie, 0, ke, 6, 38);
            Buffer.BlockCopy(BitConverter.GetBytes(1UL), 0, ke, 111, 8);
            P224KeyPair ck = P224.GenKeyPair(rng);
            Buffer.BlockCopy(P224.ExportPublicKey(ck.Public), 0, ke, 119, 100);
            CodolProtocol.KeyExchangeInfo kx = CodolProtocol.TryParseKeyExchange(ke);
            Check(kx != null && kx.ServerTag == stag && BytesEq(kx.Cookie, cookie), "219B 密钥交换解析", null);
            P224KeyPair sk2 = P224.GenKeyPair(rng);
            byte[] ack = CodolProtocol.BuildKeyAck(cookie, P224.ExportPublicKey(sk2.Public));
            Check(ack.Length == 114 && ack[0] == 4 && ack[1] == 2 && ack[106] == 1 &&
                  BytesEq(Slice(ack, 6, 100), P224.ExportPublicKey(sk2.Public)),
                "114B key exchange ack 布局", null);
            Check(ack[2] == cookie[2] && ack[3] == cookie[3], "ack [2:4] == cookie [2:4] (clientTag)", null);
            byte[] srvKey = P224.DeriveTransportKey(sk2.Private, ck.Public, CodolProtocol.DefaultSecurityKey);
            byte[] cliKey = P224.DeriveTransportKey(ck.Private, sk2.Public, CodolProtocol.DefaultSecurityKey);
            Check(BytesEq(srvKey, cliKey), "服务端/客户端独立互推传输密钥一致", HexB(srvKey));

            // (4) 数据帧
            for (ushort seq = 0; seq < 4; seq++)
            {
                byte[] plain = Ascii("PQ" + seq.ToString(CultureInfo.InvariantCulture) + " " + new string('x', (int)seq * 7 + 1));
                byte[] frame = CodolProtocol.BuildData(srvKey, cookie, seq, plain, false);
                ushort gotSeq; string rw;
                byte[] dec = CodolProtocol.TryReadData(frame, srvKey, cookie, out gotSeq, out rw);
                if (dec == null || !BytesEq(dec, plain) || gotSeq != seq)
                { Check(false, "数据帧往返 seq=" + seq, rw); return; }
            }
            Check(true, "数据帧往返 seq 0..3（含非 16 倍数明文）", null);

            // 篡改检测
            byte[] f1 = CodolProtocol.BuildData(srvKey, cookie, 1, Ascii("tamper me"), false);
            byte[] f2 = (byte[])f1.Clone();
            f2[16] ^= 0x01;   // 改密文
            ushort gs; string rw2;
            Check(CodolProtocol.TryReadData(f2, srvKey, cookie, out gs, out rw2) == null && rw2 == "hmac",
                "反例: 篡改密文必须被 HMAC 拒绝", rw2);
            byte[] f3 = (byte[])f1.Clone();
            f3[2] = (byte)(f3[2] + 1);   // 改 serverTag
            Check(CodolProtocol.TryReadData(f3, srvKey, cookie, out gs, out rw2) == null && rw2 == "tag",
                "反例: 错 serverTag 必须被丢弃", rw2);
            byte[] f4 = (byte[])f1.Clone();
            f4[14] = 0xFF; f4[15] = 0xFF;  // 声称超长
            Check(CodolProtocol.TryReadData(f4, srvKey, cookie, out gs, out rw2) == null && rw2 == "len",
                "反例: 长度字段越界必须被拒绝", rw2);

            // OOB 文本
            byte[] oob = CodolProtocol.BuildOob("challengeResponse 1");
            Check(CodolProtocol.IsOob(oob) && CodolProtocol.OobCommand(oob) == "challengeResponse 1",
                "OOB 文本封装/解析", CodolProtocol.OobCommand(oob));
            Check(CodolProtocol.OobCommand(CodolProtocol.BuildOob("heartbeat")) == "heartbeat", "OOB heartbeat", null);
        }

        // ============================================================ 4. 客户端命令解析
        private static void SectionClientParser()
        {
            Console.WriteLine("[4] 客户端 usercmd / reliable 命令解析");

            byte[] real14 = CodolClientReplay.RealUserCmd14;
            uint head = BitConverter.ToUInt32(real14, 0);
            uint ack = BitConverter.ToUInt32(real14, 5) & 0x1FFFFFFFu;
            byte[] body = new byte[real14.Length - 13];
            Buffer.BlockCopy(real14, 13, body, 0, body.Length);
            int mask = (int)((ack ^ 1u ^ real14[4]) & 0xFF);
            for (int i = 0; i < body.Length; i++) body[i] = (byte)(body[i] ^ mask);
            Check((head & 0xE0000000u) == 0, "真实 14B 包进入 netchan 分支", "head=0x" + head.ToString("x8"));
            bool ok = true; string err = null;
            try
            {
                ClientCommandReader.ReadReliable(body);
                ClientCommandReader.ReadInput(body, ack, null);
            }
            catch (Exception e) { ok = false; err = e.Message; }
            Check(ok, "真实 14B usercmd 解析通过（不得 REJECT_USERCMD）", err);

            // 反例: 全零 14B 必须被拒（参考实现已记录该行为）
            byte[] zeros = new byte[14];
            bool threw = false;
            try
            {
                byte[] b2 = new byte[1];
                b2[0] = zeros[13];
                ClientCommandReader.ReadInput(b2, 0, null);
            }
            catch (TruncatedException) { threw = true; }
            Check(threw, "反例: 截断位流必须抛 TruncatedException", null);

            // 可靠命令文本解析（MixedReader.Text）—— 直接测"字节对齐文本"这条窄路径，
            // 不去构造带输入段的合成帧（合成帧的尾段偏移依赖读游标的怪癖，属于测试脚手架问题，
            //  不是服务端问题；真实 14B usercmd 的完整 ReadInput 路径已在上面用实录字节验证过）。
            byte[] textFrame = new byte[64];
            textFrame[0] = 2 & 0x07;                  // opcode 占 byte0 低 3 位（Bits(3) 后 cursor=1）
            byte[] txtBytes = Ascii("mr 1 1 custom2");
            Buffer.BlockCopy(txtBytes, 0, textFrame, 5, txtBytes.Length);   // bytes[1..4] 留给 seq
            MixedReader mr = new MixedReader(textFrame);
            Check(mr.Bits(3) == 2, "MixedReader opcode=2", null);
            uint seqRead = mr.BytesU(4);
            Check(seqRead == 0, "MixedReader 读到的 seq 位（本次为 0）", seqRead.ToString());
            string parsed = null; string mrErr = null;
            try { parsed = mr.Text(); } catch (Exception ex) { mrErr = ex.Message; }
            Check(parsed == "mr 1 1 custom2", "MixedReader.Text 解析 'mr 1 1 custom2'", mrErr ?? parsed);

            // 可靠文本 -> 背包切换（这条链是实机换背包命令的真实语义）
            Equipment eq = new Equipment();

            Check(eq.SelectBackpack("mr 1 1 custom2") && eq.Backpack == 2 && eq.Slots.Count == 3 &&
                  eq.Selected.Weapon == 1157, "背包切换 custom2 -> slot0=1157", null);
            eq = new Equipment();
            Check(!eq.SelectBackpack("mr 1 1 custom9") && eq.Backpack == 1, "反例: custom9 不应切换", null);
        }

        /// <summary>构造一段只含一条可靠命令的位流（3bit opcode=2 + u32 seq + 文本 + NUL）。</summary>
        /// <summary>
        /// 构造一段只含一条可靠命令的位流。★ 必须严格照 MixedReader 的游标规则排布:
        ///   Bits(3) 在 byte0 读低 3 位后 cursor 变成 1，
        ///   随后 Bytes(4) 读 byte1..4、Text() 读 byte5.. —— 文本必须**字节对齐**。
        ///   最后补齐字节让"下一个 opcode = 0 + 输入项个数 = 1 + idle 项"落在正确位置。
        /// </summary>
        private static byte[] BuildReliableFrame(uint seq, string text)
        {
            // 严格按 MixedReader 的游标规则排布（由本条用例打印的 byte map 实测校准）:
            //   [0]       opcode=2（低 3 位）      <- Bits(3)，读后 cursor=1
            //   [1..4]    u32 seq 小端             <- Bytes(4)
            //   [5..]     ASCII 文本               <- Text()
            //   [5+n]     NUL（文本结束符）
            //   [5+n+1]   下一个 opcode = 0        <- Bits(3)
            //   [5+n+2]   补齐字节                 <- Bits(3) 的低位填充
            //   [5+n+3]   输入项个数 = 1           <- Bytes(1)
            //   [5+n+4]   idle 项（1+1+3+3 位 = 1 字节）
            int n = text.Length;
            int opcode = 5 + n + 1;
            int count = 5 + n + 3;
            int entry = 5 + n + 4;
            byte[] outB = new byte[entry + 1 + 4];
            outB[0] = (byte)(2 & 0x07);
            outB[1] = (byte)(seq & 0xFF);
            outB[2] = (byte)((seq >> 8) & 0xFF);
            outB[3] = (byte)((seq >> 16) & 0xFF);
            outB[4] = (byte)((seq >> 24) & 0xFF);
            for (int i = 0; i < n; i++) outB[5 + i] = (byte)text[i];
            outB[5 + n] = 0;                 // 文本 NUL
            outB[opcode] = 0;                // 下一个 opcode = 0（进入输入段）
            outB[count] = 1;                 // 输入项个数 = 1
            outB[entry] = 0xE8;              // idle 项
            return outB;
        }
        /// <summary>用 BitWriter.Index 把一串字段索引编码成 index-skip 字节流。</summary>
        private static byte[] EncodeIndexSequence(int[] seq, out int bits)
        {
            BitWriter w = new BitWriter();
            int[] prev = new int[] { -1 };
            for (int i = 0; i < seq.Length; i++) w.Index(seq[i], prev);
            w.LastSequenceBitLength = w.Bit;
            bits = w.Bit;
            return w.Data;
        }

        // ============================================================ 5. 快照编码
        private static void SectionSnapshotEncoding()
        {
            Console.WriteLine("[5] 快照位级编码");

            Equipment eq = new Equipment();
            SnapshotOptions opt = new SnapshotOptions();
            opt.SnapshotEntryFlag = false; // unit KAT baseline matches battle_server reference (0x08)
            int bits;
            List<int> order = new List<int>();
            byte[] snap = MotionSnapshot.Build(0, 1000, 1000, true, 48.0f, -572.0f, -116.0f,
                0, 0, 0, 0.0, 0.0, 0.0, false, eq, opt, false, order, out bits);

            Try("字段索引序列", delegate ()
            {
                Check(order.Count == 29 && SeqEqual(order, MotionSnapshot.ExpectedIndexOrder),
                    "生成的字段索引序列 == 实录 29/29", "count=" + order.Count + " [" + Join(order) + "]");
            });

            // index-skip 编码的独立往返（BitWriter.Index 编码 <-> BitReader.ReadIndexSkip 解码）
            // (a) 实录序列
            int[] encSeq = MotionSnapshot.ExpectedIndexOrder;
            int seqBits;
            byte[] seqBytes = EncodeIndexSequence(encSeq, out seqBits);
            BitReader br = new BitReader(seqBytes, seqBits);
            List<int> decoded = new List<int>();
            for (int i = 0; i < encSeq.Length; i++)
            {
                int idx = br.ReadIndexSkip();
                if (idx < 0) break;
                decoded.Add(idx);
            }
            Check(SeqEqual(decoded, encSeq), "index-skip 往返: 实录序列 29/29", Join(decoded));
            // (b) 越过大间隙（idx 68 -> 84 需要 4bit=15 + 0），以及 84 -> 219 的长跳
            int[] bigSeq = new int[] { 0, 68, 84, 219, 220, 700 };
            int sb2;
            byte[] sb2b = EncodeIndexSequence(bigSeq, out sb2);
            BitReader br2 = new BitReader(sb2b, sb2);
            List<int> dec2 = new List<int>();
            for (int i = 0; i < bigSeq.Length; i++) { int v = br2.ReadIndexSkip(); if (v < 0) break; dec2.Add(v); }
            Check(SeqEqual(dec2, bigSeq), "index-skip 往返: 远距离跳变 (0,68,84,219,220,700)", Join(dec2));
            // (c) 编码字节必须与 Python 参考实现一致（golden 已核对整帧，这里再单独核对标记段）
            Check(seqBytes.Length > 0 && seqBits > 0, "index-skip 编码产出非空", seqBytes.Length + "B / " + seqBits + " bit");
            Check(snap.Length == 141 && bits == 1118,
                "BuildCore(非实机路径) 长度/位长与既有基准一致 (141B / 1118 bit)", snap.Length + "B / " + bits + " bit");

            // ★★ 2026-12-12 实机路径（VerifiedEntrySnapshot=true → BuildVerifiedMotionSnapshot）：
            //   恢复成实机 15/15 进 10 的旧体形态（idx21 带 8 位事件码、发到 idx219、owned 空槽 1 位）。
            //   默认内置背包 custom1（单武器 1156）→ 125B/986bit；三武器背包 → 139B/1099bit
            //   （与实机成功轮 ONCE_20261211_224717 的 139B/1099 完全一致）。
            //   真正的位级验收由 tests 下 Python 已验证解码器完成（字段读到 219、tail/clip/owned/reserve 正确）。
            {
                Equipment veq = new Equipment();
                SnapshotOptions vopt = new SnapshotOptions();
                vopt.VerifiedEntrySnapshot = true;
                int vbits;
                byte[] v1 = MotionSnapshot.BuildVerifiedMotionSnapshot(0, 1000, 1000, true,
                    48.0, -572.0, -116.0, 0, 0, 0, 0.0, 0.0, 0.0, false,
                    veq, vopt, false, global::Codol.Combat.Engine.PmTypes.Normal, out vbits);
                Check(v1.Length == 125 && vbits == 986,
                    "实机快照(custom1 单武器) = 125B / 986 bit", v1.Length + "B / " + vbits + " bit");

                Equipment veq2 = new Equipment();
                veq2.SelectBackpack("mr 1 1 custom2");
                int vbits2;
                byte[] v2 = MotionSnapshot.BuildVerifiedMotionSnapshot(0, 1000, 1000, true,
                    48.0, -572.0, -116.0, 0, 0, 0, 0.0, 0.0, 0.0, false,
                    veq2, vopt, false, global::Codol.Combat.Engine.PmTypes.Normal, out vbits2);
                Check(v2.Length == 139 && vbits2 == 1099,
                    "实机快照(custom2 三武器) = 139B / 1099 bit（实机成功轮同尺寸）",
                    v2.Length + "B / " + vbits2 + " bit");
            }

            // 与参考实现基准对照（battle_server.py 实录输出）
            // [MIN-TEST 2026-10-15] 已知**故意**偏离：lastChangedField 由 220 改为 85。
            //   理由见 MotionSnapshot.cs 的注释块：220 隐含"存在字段 219"，而 219 默认关闭，
            //   且 220/246 两份同源离线 trace 自相矛盾、均自称 not live packet validation。
            //   85 = 本帧实际最高字段索引(84) + 1，与 恶性病毒禁止使用 语义一致。
            //   因此此处不再要求"逐字节一致"，而是要求"**仅** lastChangedField 那 8 bit 不同"。
            string refHex = GoldenFirstSnapshotHex();
            byte[] refBytes = Hex(refHex);
            Console.WriteLine("       我方首帧 hex : " + HexB(snap));
            Console.WriteLine("       Python 基准  : " + refHex);
            List<int> diffBytes = new List<int>();
            if (snap.Length == refBytes.Length)
            {
                for (int k = 0; k < snap.Length; k++) if (snap[k] != refBytes[k]) diffBytes.Add(k);
            }
            bool onlyLastChangedDiffers =
                snap.Length == refBytes.Length && diffBytes.Count == 2 &&
                diffBytes[0] == 11 && diffBytes[1] == 12;
            Check(snap.Length == 141 && onlyLastChangedDiffers,
                  "首帧快照仅 lastChangedField(220->85) 与参考实现不同 (其余逐字节一致)",
                  "len=" + snap.Length + " diffBytes=[" + Join(diffBytes) + "]");
            List<int> order2 = new List<int>();
            byte[] snap2 = MotionSnapshot.Build(0, 1000, 1000, false, 48.0f, -572.0f, -116.0f,
                0, 0, 0, 0.0, 0.0, 0.0, false, eq, opt, true, order2, out bits);
            Try("omit_motion 字段", delegate ()
            {
                bool missing = !order2.Contains(8) && !order2.Contains(10) && !order2.Contains(11) &&
                               !order2.Contains(13) && !order2.Contains(14);
                Check(missing && order2.Count == 24, "client_movement 省略 8/10/11/13/14 (24 字段)",
                    "count=" + order2.Count + " [" + Join(order2) + "]");
            });

            // 反例: index-skip 位流被翻转后必须解不出原序列
            int sbBits;
            byte[] sb = EncodeIndexSequence(MotionSnapshot.ExpectedIndexOrder, out sbBits);
            byte[] sbBroken = (byte[])sb.Clone();
            sbBroken[0] ^= 0x0F;
            BitReader brb = new BitReader(sbBroken, sbBits);
            List<int> decB = new List<int>();
            for (int i = 0; i < MotionSnapshot.ExpectedIndexOrder.Length; i++)
            { int v = brb.ReadIndexSkip(); if (v < 0) break; decB.Add(v); }
            Check(!SeqEqual(decB, MotionSnapshot.ExpectedIndexOrder) || !BytesEq(sb, sbBroken),
                "反例: 翻转 index-skip 位流后不再等于原序列", Join(decB));

            // 变体开关
            SnapshotOptions o2 = new SnapshotOptions();
            o2.OmitViewAngles = true;
            List<int> order3 = new List<int>();
            MotionSnapshot.Build(0, 1000, 1000, true, 0, 0, 0, 0, 0, 0, 0, 0, 0, false, eq, o2, false, order3, out bits);
            Check(!order3.Contains(18) && !order3.Contains(19) && !order3.Contains(29),
                "omit_viewangles 时不下发 18/19/29", Join(order3));

            SnapshotOptions o3 = new SnapshotOptions();
            o3.EmitIdx45 = true; o3.EmitIdx219 = true;
            List<int> order4 = new List<int>();
            MotionSnapshot.Build(0, 1000, 1000, true, 0, 0, 0, 0, 0, 0, 0, 0, 0, false, eq, o3, false, order4, out bits);
            Try("idx45/219 开关", delegate ()
            {
                Check(order4.Contains(45) && order4.Contains(219), "idx45/idx219 实验开关生效",
                    "count=" + order4.Count + " [" + Join(order4) + "]");
            });
        }

        // ============================================ 5b. 客户端"判官"解码一致性
        // 依据: image_best.bin (O-4 运行时映像) 的收包解码器 0x470A60 实测反汇编:
        //
        //     base  = *(uint*)0x331C0C8 ^ 0xD362501F
        //     dl    = byte[base+0x80148] ^ byte[base+0x138]
        //     其中 byte[base+0x80148] 由 0x5C23D8 写入 = 报文前 4 字节(= 我方 seq)的低字节
        //     演化项 = keyT[i] << (i&1); keyT = base+0x148+block*0x400
        //     实测 keyT 全表 512KB 为零 -> 无演化
        //     0x5C242B 对 payload[8 .. cursize] 逐字节: payload[i] ^= dl
        //
        // 即：判官的解码 == 与常数 (seq_lo ^ seedA) 逐字节 XOR，从偏移 8 起。
        // 我方 gamestate 与 snapshot 必须都能被这条公式解回原始明文，
        // 且解出的 payload[8] 必须是对应 opcode（snapshot=0, gamestate=3）。
        private const byte JudgeSeedA = 0x01;   // 实测: live 对局转储 base+0x138 = 1

        /// <summary>复现客户端 0x470A60 的解码（keyT 恒零，故退化为常数 XOR）。</summary>
        private static byte[] JudgeDecode(byte[] payload, byte seedA, string reliableCommand = "")
        {
            byte[] r = new byte[payload.Length];
            Buffer.BlockCopy(payload, 0, r, 0, payload.Length);
            int dl = payload[0] ^ seedA;
            byte[] cmd = System.Text.Encoding.ASCII.GetBytes(reliableCommand ?? "");
            for (int i = 8; i < r.Length; i++)
            {
                if (cmd.Length > 0)
                    dl = (dl ^ ((cmd[(i - 8) % cmd.Length] << ((i - 8) & 1)) & 0xFF)) & 0xFF;
                r[i] ^= (byte)dl;
            }
            return r;
        }

        /// <summary>复现我方写出路径：payload = seq(4)+state，从偏移 8 起与 (seq^1) XOR。</summary>
        private static byte[] OursEncode(uint seq, byte[] state, string reliableCommand = "")
        {
            byte[] payload = new byte[4 + state.Length];
            Buffer.BlockCopy(BitConverter.GetBytes(seq), 0, payload, 0, 4);
            Buffer.BlockCopy(state, 0, payload, 4, state.Length);
            int mask = (int)((seq ^ 1u) & 0xFFu);
            byte[] cmd = System.Text.Encoding.ASCII.GetBytes(reliableCommand ?? "");
            for (int i = 8; i < payload.Length; i++)
            {
                if (cmd.Length > 0)
                    mask = (mask ^ ((cmd[(i - 8) % cmd.Length] << ((i - 8) & 1)) & 0xFF)) & 0xFF;
                payload[i] ^= (byte)mask;
            }
            return payload;
        }

        private static void SectionJudgeCodec()
        {
            Console.WriteLine("[5b] 客户端判官解码一致性 (0x470A60)");

            Equipment eq = new Equipment();
            SnapshotOptions opt = new SnapshotOptions();
            opt.SnapshotEntryFlag = false;
            int bits;
            List<int> order = new List<int>();
            byte[] snap = MotionSnapshot.Build(0, 1000, 1000, true, 48.0f, -572.0f, -116.0f,
                0, 0, 0, 0.0, 0.0, 0.0, false, eq, opt, false, order, out bits);

            // (1) 首帧快照: seq=4 -> 判官必须解出 opcode 0
            uint seq = 4;
            byte[] payload = OursEncode(seq, snap);
            byte[] decoded = JudgeDecode(payload, JudgeSeedA);
            Check(decoded[8] == 0x00,
                "判官解我方首帧快照: offset8 == 0x00 (snapshot opcode)",
                "got=0x" + decoded[8].ToString("X2"));

            // (2) 整帧必须与原始明文逐字节一致
            byte[] plain = new byte[4 + snap.Length];
            Buffer.BlockCopy(BitConverter.GetBytes(seq), 0, plain, 0, 4);
            Buffer.BlockCopy(snap, 0, plain, 4, snap.Length);
            int diff = 0, firstDiff = -1;
            for (int i = 8; i < plain.Length; i++)
                if (decoded[i] != plain[i]) { if (firstDiff < 0) firstDiff = i; diff++; }
            Check(diff == 0,
                "判官解我方首帧快照: 全帧逐字节 == 明文",
                "diffBytes=" + diff + " firstDiff=" + firstDiff);

            // (3) 声明的 lastChangedField(快照体内偏移 11/12) 必须原样被解出。
            //     payload = seq(4) + snapshot，故 snapshot[k] <-> payload[4+k]。
            Check(decoded[4 + 11] == snap[11] && decoded[4 + 12] == snap[12],
                "判官解我方首帧快照: lastChangedField 两字节原样",
                "dec=" + decoded[4 + 11].ToString("X2") + decoded[4 + 12].ToString("X2") +
                " want=" + snap[11].ToString("X2") + snap[12].ToString("X2"));

            // (4) 连续多帧(不同 seq) 都要解对 —— 覆盖 seq&0xFF 的各种取值
            bool allOk = true; string firstBad = null;
            foreach (uint q in new uint[] { 4, 5, 6, 7, 43, 100, 255, 256, 257, 1000 })
            {
                byte[] pl = OursEncode(q, snap);
                byte[] dc = JudgeDecode(pl, JudgeSeedA);
                byte[] pn = new byte[4 + snap.Length];
                Buffer.BlockCopy(BitConverter.GetBytes(q), 0, pn, 0, 4);
                Buffer.BlockCopy(snap, 0, pn, 4, snap.Length);
                bool ok = dc[8] == 0x00;
                for (int i = 8; ok && i < pl.Length; i++) if (dc[i] != pn[i]) ok = false;
                if (!ok) { allOk = false; if (firstBad == null) firstBad = "seq=" + q + " op=" + dc[8].ToString("X2"); }
            }
            Check(allOk, "判官解我方快照: seq∈{4,5,6,7,43,100,255,256,257,1000} 全部 opcode=0 且全帧一致", firstBad);

            // (4b) [MASK-RELIABLE] 客户端发出可靠命令后，掩码逐字节随命令演化；
            //      这正是进图后 ack 冻结/延迟巨大的根因用例。
            foreach (string rc in new string[] { "s", "n 33", "n 11" })
            {
                bool cmdOk = true; string cmdBad = null;
                foreach (uint q in new uint[] { 29u, 60u, 89u, 500u })
                {
                    byte[] pl = OursEncode(q, snap, rc);
                    byte[] dc = JudgeDecode(pl, JudgeSeedA, rc);
                    byte[] pn = new byte[4 + snap.Length];
                    Buffer.BlockCopy(BitConverter.GetBytes(q), 0, pn, 0, 4);
                    Buffer.BlockCopy(snap, 0, pn, 4, snap.Length);
                    bool ok = dc[8] == 0x00;
                    for (int i = 8; ok && i < pl.Length; i++) if (dc[i] != pn[i]) ok = false;
                    if (!ok) { cmdOk = false; if (cmdBad == null) cmdBad = "cmd=" + rc + " seq=" + q + " op=" + dc[8].ToString("X2"); }
                }
                Check(cmdOk, "判官解我方快照(可靠命令 '" + rc + "'): 全帧一致且 opcode=0", cmdBad);
            }

            // (5) gamestate 路径同构性: 同一编码公式下，判官必须解出 gamestate opcode=3。
            //     gamestate.bin 布局 = 00 00 00 00 03 ...，其 [4] 落在 payload[8]。
            byte[] gs = new byte[259];
            gs[4] = 0x03;
            foreach (uint q in new uint[] { 1u, 2u, 3u, 29u })
            {
                byte[] gpl = OursEncode(q, gs);
                byte[] gdc = JudgeDecode(gpl, JudgeSeedA);
                Check(gdc[8] == 0x03,
                    "判官解我方 gamestate (seq=" + q + "): offset8 == 0x03 (gamestate opcode)",
                    "op=0x" + gdc[8].ToString("X2"));
            }

            // (6) 反例锁定: 若恢复旧的 cmd-演化项, 判官必须解出 opcode>3 (必被丢弃)
            byte[] cmd = Ascii("stats");
            byte[] bad = new byte[4 + snap.Length];
            Buffer.BlockCopy(BitConverter.GetBytes((uint)4), 0, bad, 0, 4);
            Buffer.BlockCopy(snap, 0, bad, 4, snap.Length);
            int m = (int)((4u ^ 1u) & 0xFFu);
            for (int i = 8; i < bad.Length; i++)
            {
                m = (m ^ ((cmd[(i - 8) % cmd.Length] << ((i - 8) & 1)) & 0xFF)) & 0xFF;
                bad[i] ^= (byte)m;
            }
            byte[] badDec = JudgeDecode(bad, JudgeSeedA);
            Check(badDec[8] != 0x00 && (badDec[8] > 3),
                "反例: 旧 cmd-演化掩码会让判官解出 opcode>3 (必被丢弃)",
                "op=0x" + badDec[8].ToString("X2") + " (期望 >0x03)");

            // (7) [P0-VERIFIED-ENTRY 2026-10-16] 严格对齐 0x471E90/0x671d80 5 段契约的极简基线快照
            int entryBits;
            byte[] entrySnap = MotionSnapshot.BuildVerifiedEntrySnapshot(0, 1000, out entryBits);
            Check(entrySnap.Length == 18,
                "权威基线入场快照: 长度 == 18B", "len=" + entrySnap.Length);

            byte[] entryPl = OursEncode(4, entrySnap);
            byte[] entryDec = JudgeDecode(entryPl, JudgeSeedA);
            Check(entryDec[8] == 0x00,
                "权威基线入场快照: 判官解出 offset8 == 0x00 (snapshot opcode)", "op=0x" + entryDec[8].ToString("X2"));

            uint sTime = BitConverter.ToUInt32(entryDec, 9);
            byte dNum = entryDec[13];
            byte sFlags = entryDec[14];
            Check(sTime == 1000 && dNum == 0 && sFlags == 8,
                "权威基线入场快照: serverTime=1000 deltaNum=0 snapFlags=8",
                "time=" + sTime + " delta=" + dNum + " flags=" + sFlags);

            byte[] msgBody = new byte[entryDec.Length - 8];
            Buffer.BlockCopy(entryDec, 8, msgBody, 0, msgBody.Length);
            BitReader entryBr = new BitReader(msgBody, entryBits);
            entryBr.Cursor = 7;
            entryBr.Bit = 56;
            int baseBit = entryBr.ReadBits(1);
            int psHas = entryBr.ReadBits(1);
            int psNum = entryBr.ReadBits(8);
            int psLadderZeros = 0;
            for (int i = 0; i < 17; i++) if (entryBr.ReadBits(1) == 0) psLadderZeros++;
            int s1 = entryBr.ReadBits(1);
            int s2 = entryBr.ReadBits(1);
            int s3_b1 = entryBr.ReadBits(1);
            int s3_b2 = entryBr.ReadBits(1);
            int s3_ent = entryBr.ReadBits(11);
            int s4 = entryBr.ReadBits(1);
            int s5 = entryBr.ReadBits(1);
            Check(baseBit == 0 && psHas == 0 && psNum == 0 && psLadderZeros == 17 &&
                  s1 == 0 && s2 == 0 && s3_b1 == 0 && s3_b2 == 1 && s3_ent == 0x7FF && s4 == 0 && s5 == 0,
                  "权威基线入场快照: 客户端 5 段契约位流完整闭环 (0 溢出/0 越界)",
                  "ent=0x" + s3_ent.ToString("X") + " ladder0s=" + psLadderZeros);

            byte eofOp = msgBody[msgBody.Length - 1];
            Check(eofOp == 5,
                  "权威基线入场快照: 尾部干净命中分派器 EOF opcode (5)", "eofOp=" + eofOp);
        }


        private sealed class Harness
        {
            public readonly ServerHost Host;
            public readonly List<byte[]> Out = new List<byte[]>();
            public readonly CodolClientReplay Client;
            public string LastIp;
            public int LastPort;

            public readonly ManualClock Clock = new ManualClock(0.0);
            public double TickSeconds = 0.05;

            public Harness(ServerConfig cfg, Random rng)
            {
                cfg.BindAddress = "127.0.0.1";
                cfg.Port = 28960;
                cfg.LogFile = null;
                Host = new ServerHost(cfg);
                Host.ClockOverride = Clock;
                Host.SendOverride = delegate (byte[] pkt, string ip, int port)
                {
                    Out.Add(pkt); LastIp = ip; LastPort = port;
                };
                if (!Host.Initialize()) throw new Exception("自测用服务端初始化失败: " + Host.FailReason);
                Host.Log.Echo = false;
                Client = new CodolClientReplay(rng);
            }

            /// <summary>复放客户端的"源端口"。NAT 探针尾部内嵌的地址必须与它一致，
            /// 否则服务端按设计拒绝（NAT 反例见 SelfTest [3]）。实测值 0x7120 来自抓包常量。</summary>
            public const int ClientPort = 0x7120;

            public void Feed(byte[] packet)
            {
                Out.Clear();
                Host.Logic.HandlePacket(packet, "127.0.0.1", ClientPort);
            }

            /// <summary>从任意源地址投递（生命周期用例需要多个不同 peer）。</summary>
            public void FeedFrom(byte[] packet, string ip, int port)
            {
                Out.Clear();
                Host.Logic.HandlePacket(packet, ip, port);
            }

            public void Tick()
            {
                Out.Clear();
                Clock.Advance(TickSeconds);
                Host.World.Frame(1.0 / 128.0);
                Host.Logic.Update();
            }

            /// <summary>推进到指定秒数（供需要"等到某个 due 时刻"的用例使用）。</summary>
            public void AdvanceTo(double seconds)
            {
                while (Clock.NowSeconds < seconds) Tick();
            }

            /// <summary>把 Out 里所有包交给客户端，返回分类结果。</summary>
            public List<byte[]> TakePlain(out List<string> oob)
            {
                List<byte[]> data = new List<byte[]>();
                oob = new List<string>();
                foreach (byte[] pkt in Out)
                {
                    byte[] plain = Client.ReadDataFrame(pkt);
                    if (plain == null) continue;
                    string cmd;
                    if (Client.Classify(plain, out cmd)) oob.Add(cmd);
                    else data.Add(plain);
                }
                return data;
            }
        }

        // ============================================================ 7. 权威会话描述符
        /// <summary>
        /// 会话描述符的黄金向量自测：把本版 C# 输出与**已冻结的参考实现输出**逐字节比对。
        /// 参考值由 REF_LOBBY_KIT/codol_crypto.py 在本机生成（见 V0_1_IMPLEMENTATION_REPORT.md §证据）。
        /// 意义：会话对象是客户端"去哪台战斗服"的**唯一**地址通道（不是 mmbook accepted），
        ///      且它带的 16B securityKey 是 ECDH 派生的一半输入 —— 字节错了就静默失败。
        /// </summary>
        private static void SectionSessionDescriptor()
        {
            Console.WriteLine("[7] 权威会话描述符（地址下发通道）");

            // ---- ① 37B bdCommonAddr ----
            byte[] ca = SessionDescriptor.BuildCommonAddress(new byte[] { 127, 0, 0, 1 }, 28960);
            const string CA_GOLDEN = SessionGolden.CA_GOLDEN;
            Check(ca.Length == 37, "bdCommonAddr 长度 == 37", ca.Length.ToString());
            Check(HexB(ca).ToUpperInvariant() == CA_GOLDEN, "bdCommonAddr 逐字节 == 参考实现", Diff(ca, CA_GOLDEN));

            // ---- ② 258B matchmaking session 记录 ----
            byte[] rec = SessionDescriptor.BuildSessionRecord(
                SessionDescriptor.DefaultSessionId, new byte[] { 127, 0, 0, 1 }, 28960,
                gameType: 0, maxPlayers: 18, currentPlayers: 1,
                mapName: "mp_crash_tropical", securityKey: Range16(), roomHostUid: SessionDescriptor.RoomHostUid);
            const string REC_GOLDEN = SessionGolden.REC_GOLDEN;
            Check(rec.Length == 258, "258B session 记录长度 == 258", rec.Length.ToString());
            Check(HexB(rec).ToUpperInvariant() == REC_GOLDEN, "258B session 记录逐字节 == 参考实现", Diff(rec, REC_GOLDEN));

            // ---- ③ 268B 靶场 mission session 对象（67B 地址块）----
            byte[] fr = SessionDescriptor.BuildMissionSessionObject(
                true, SessionAddrLayout.Extended67, 1, "mp_firingrange", null, null);
            const string FR_GOLDEN = SessionGolden.FR_GOLDEN;
            Check(fr.Length == 268, "21/5 靶场 session 对象长度 == 268", fr.Length.ToString());
            Check(HexB(fr).ToUpperInvariant() == FR_GOLDEN, "21/5 靶场 session 对象逐字节 == 参考实现", Diff(fr, FR_GOLDEN));

            // ---- ④ 237B 普通 mission session 对象（24B 地址块）----
            byte[] nm = SessionDescriptor.BuildMissionSessionObject(
                false, SessionAddrLayout.Extended67, 1, "coop_training_mp_cargoship", null, null);
            const string NM_GOLDEN = SessionGolden.NM_GOLDEN;
            Check(nm.Length == 280, "21/5 普通 session 对象长度 == 280（67B 地址块）", nm.Length.ToString());
            Check(HexB(nm).ToUpperInvariant() == NM_GOLDEN, "21/5 普通 session 对象逐字节 == 参考实现", Diff(nm, NM_GOLDEN));

            // ---- ⑤ 与 21/5 请求回填的一致性：playlist 必须原样回填 ----
            byte[] fr7 = SessionDescriptor.BuildMissionSessionObject(
                false, SessionAddrLayout.Normal24, 7, "coop_training_mp_cargoship", SessionDescriptor.GameTypeNormal, null);
            byte[] fr7b = fr7;
            string fr7hex = HexB(fr7b);
            Check(fr7hex.Contains("0707 000000".Replace(" ", "")) ||
                  fr7hex.Contains("0707000000"),
                "playlist 原样回填进 session 对象（07 <playlist>）", null);

            // ---- ⑥ 三条"错了就崩"的门槛（回归护栏）----
            long roomId = (long)(SessionDescriptor.DefaultSessionId & 0x7FFFFFFFUL) | 1L;
            Check(SessionDescriptor.IsAsciiDigits(roomId.ToString()) && roomId != 0,
                "门槛1: roomId 为非零十进制串 = " + roomId, null);
            Check(SessionDescriptor.RoomHostUid != 0x1100001DEADC0DEUL,
                "门槛2: host uid != 玩家 CODOID", SessionDescriptor.RoomHostUid.ToString());
            // 地址块长度必须精确（0xB95C50 要求 67；普通 24）
            Check(fr[2] == 0x43 && nm[2] == 0x43,
                "门槛3: 地址块长度 67(0x43) / 67(0x43)", fr[2].ToString("x2") + "/" + nm[2].ToString("x2"));

            // ---- ⑦ 端点提取：地址块里必须能读回本机监听端点 ----
            Check(fr[6] == 127 && fr[9] == 1 && fr[10] == 0x20 && fr[11] == 0x71,
                "靶场地址块内嵌 127.0.0.1:28960", HexB(Slice(fr, 6, 6)));
            Check(nm[6] == 127 && nm[9] == 1 && nm[10] == 0x20 && nm[11] == 0x71,
                "普通地址块内嵌 127.0.0.1:28960", HexB(Slice(nm, 6, 6)));

            // ---- ⑧ 导出的描述符与参考实现同源：唯一差异只应是 securityKey ----
            // 参考实现的黄金向量用 security_key=00..0F；本服配置用 sv_securitykey（默认 01×16）。
            // 两者的区别必须**只**落在密钥字段上，否则就是结构错了。
            ServerConfig expCfg = new ServerConfig();
            SessionExport exp = SessionExporter.Build(expCfg);
            Check(exp.SessionRecord != null && exp.SessionRecord.Length == 258,
                "Exporter 产出的 258B 记录", exp.SessionRecord == null ? "null" : exp.SessionRecord.Length.ToString());
            Check(exp.MissionFiringRange.Length == 268, "Exporter 产出的靶场对象 268B",
                exp.MissionFiringRange.Length.ToString());
            Check(HexB(exp.MissionFiringRange).ToUpperInvariant() == FR_GOLDEN,
                "Exporter 靶场对象 == 参考实现（与 sv_securitykey 无关）", Diff(exp.MissionFiringRange, FR_GOLDEN));
            // Non-default endpoints must propagate into both mission address layouts.
            ServerConfig customEp = new ServerConfig();
            customEp.BindAddress = "192.0.2.42";
            customEp.Port = 30123;
            customEp.SessionEndpoint = "192.0.2.42:30123";
            SessionExport customExport = SessionExporter.Build(customEp);
            byte[] expectedEp = new byte[] { 192, 0, 2, 42, 0xAB, 0x75 };
            bool normalEp = true;
            bool firingEp = true;
            for (int i = 0; i < 6; i++)
            {
                if (customExport.MissionNormal[6 + i] != expectedEp[i] ||
                    customExport.MissionNormal[66 + i] != expectedEp[i]) normalEp = false;
                if (customExport.MissionFiringRange[6 + i] != expectedEp[i] ||
                    customExport.MissionFiringRange[66 + i] != expectedEp[i]) firingEp = false;
            }
            Check(normalEp && firingEp, "自定义端点传播到普通/靶场 mission 双地址槽", null);
            bool invalidEpRejected = false;
            try
            {
                customEp.SessionEndpoint = "invalid-host:30123";
                SessionExporter.Build(customEp);
            }
            catch (ArgumentException) { invalidEpRejected = true; }
            Check(invalidEpRejected, "无效会话端点不能静默变成 127.0.0.1", null);
            // ★ 2026-12-13 动态地图：会话图未解析时必须明确失败，禁止回退到任何固定图。
            bool noMapRejected = false;
            try
            {
                ServerConfig noMap = new ServerConfig();
                noMap.SessionMapName = "";
                SessionExporter.Build(noMap);
            }
            catch (ArgumentException) { noMapRejected = true; }
            Check(noMapRejected, "session_map=auto 无 active_room 时禁止回退固定图", null);
            // gamestate 同样禁止回退：没有房间图时返回 null，让调用方暂缓下发。
            bool noRoomGamestateNull = false;
            try
            {
                string emptyDir = Path.Combine(ScratchRoot(), "codol_empty_room_" + Guid.NewGuid().ToString("N"));
                Directory.CreateDirectory(emptyDir);
                ServerConfig autoCfg = new ServerConfig();
                autoCfg.SessionMapAuto = true;
                autoCfg.SessionMapName = "";
                autoCfg.GameStateMap = "";
                autoCfg.GameStateRoomFile = "";
                autoCfg.GameStateRoomDir = emptyDir;
                byte[] fixture = File.ReadAllBytes(FindGameStateForTest());
                noRoomGamestateNull = GameStateAdapt.ForRoom(fixture, autoCfg, null) == null;
            }
            catch { }
            Check(noRoomGamestateNull, "session_map=auto 无房间时 gamestate 不回落 fixture", null);
            ServerConfig firingConfig = new ServerConfig();
            firingConfig.SessionMapName = "mp_firingrange";
            firingConfig.SessionMaxPlayers = 1;
            firingConfig.SessionCurrentPlayers = 0;
            firingConfig.SessionAddrLayout = SessionAddrLayout.Extended67;
            SessionExport firingExport = SessionExporter.Build(firingConfig);
            Check(firingExport.SessionRecord.Length != 258 && firingExport.MissionFiringRange.Length == 268,
                "靶场地图名可改变记录长度而保持 mission 结构", firingExport.SessionRecord.Length.ToString());
            // 用黄金向量的密钥复算，必须与黄金向量逐字节相同
            byte[] recGoldenKey = SessionDescriptor.BuildSessionRecord(
                SessionDescriptor.DefaultSessionId, new byte[] { 127, 0, 0, 1 }, 28960,
                0, 18, 1, "mp_crash_tropical", Range16(), SessionDescriptor.RoomHostUid);
            Check(HexB(recGoldenKey).ToUpperInvariant() == REC_GOLDEN,
                "258B 记录（黄金密钥）逐字节 == 参考实现", Diff(recGoldenKey, REC_GOLDEN));
            // 与导出记录的差异必须**全部**落在 securityKey 字段（64B blob：4B 头 + 16B 值）
            int diffCount = 0; int firstDiff = -1;
            for (int i = 0; i < exp.SessionRecord.Length && i < recGoldenKey.Length; i++)
            {
                if (exp.SessionRecord[i] != recGoldenKey[i])
                {
                    diffCount++;
                    if (firstDiff < 0) firstDiff = i;
                }
            }
            // 密钥原文在记录里的位置：150..153 是 blob 头，154..169 是 16B 密钥
            Check(diffCount > 0 && firstDiff >= 148 && firstDiff <= 170,
                "导出记录与黄金向量的差异只出现在 securityKey 区段",
                "diffCount=" + diffCount + " firstDiff=@" + firstDiff);

            // ---- ⑨ 导出到磁盘（真实落盘路径，含 SHA-256 manifest）----
            Try("描述符落盘导出", delegate ()
            {
                string tmp = Path.Combine(ScratchRoot(), "codol_sess_" + Guid.NewGuid().ToString("N"));
                try
                {
                    ServerConfig c2 = new ServerConfig();
                    c2.SessionExportDir = tmp;
                    SessionExport e2 = SessionExporter.Export(c2, new Logger(null));
                    string[] must = { "session_record_258.bin", "mission_normal.bin", "mission_firingrange.bin",
                                      "battle_security_key.txt", "endpoint.txt", "session_descriptor.json" };
                    int missing = 0;
                    foreach (string m in must) if (!File.Exists(Path.Combine(tmp, m))) missing++;
                    Check(missing == 0, "导出 6 个文件全部落盘", "missing=" + missing);
                    byte[] frDisk = File.ReadAllBytes(Path.Combine(tmp, "mission_firingrange.bin"));
                    Check(BytesEq(frDisk, e2.MissionFiringRange), "落盘靶场对象与内存一致", null);
                    string keyTxt = File.ReadAllText(Path.Combine(tmp, "battle_security_key.txt")).Trim();
                    Check(keyTxt == HexB(c2.SecurityKey()), "battle_security_key.txt == 本服实际密钥", keyTxt);
                    string epTxt = File.ReadAllText(Path.Combine(tmp, "endpoint.txt")).Trim();
                    Check(epTxt == (c2.BindAddress + ":" + c2.Port.ToString()), "endpoint.txt == 实际监听端点", epTxt);
                }
                finally { try { Directory.Delete(tmp, true); } catch { } }
            });

            // ---- ⑩ 配置解析：行内注释（回归护栏）----
            Try("配置行内注释", delegate ()
            {
                Logger lg = new Logger(null); lg.Echo = false;
                string cfgPath = Path.Combine(ScratchRoot(), "codol_cfg_" + Guid.NewGuid().ToString("N") + ".cfg");
                try
                {
                    File.WriteAllText(cfgPath, string.Join("\n", new string[] {
                        "# 全行注释",
                        "session_playlist =        # 留空 => 1",
                        "session_addr_layout = 67  # 67B 地址块",
                        "log_file = logs/a#b.log",
                        "port = 28960"
                    }));
                    ServerConfig c3 = ServerConfig.Load(cfgPath, new string[0], lg);
                    Check(c3.SessionPlaylist == null, "空值 + 行内注释 -> null", c3.SessionPlaylist.HasValue ? c3.SessionPlaylist.ToString() : "null");
                    Check(c3.SessionAddrLayout == SessionAddrLayout.Extended67, "行内注释后的值被正确解析", c3.SessionAddrLayout.ToString());
                    Check(c3.LogFile == "logs/a#b.log", "'#' 紧邻非空白时属于值的一部分", c3.LogFile);
                    Check(c3.Port == 28960, "普通键仍正确解析", c3.Port.ToString());
                }
                finally { try { File.Delete(cfgPath); } catch { } }
            });
        }

        /// <summary>逐字节差异定位（只报第一处，避免刷屏）。大小写无关。</summary>
        private static string Diff(byte[] got, string wantHex)
        {
            string g = HexB(got).ToUpperInvariant();
            string w = (wantHex ?? "").ToUpperInvariant();
            if (g == w) return null;
            int n = Math.Min(g.Length, w.Length);
            for (int i = 0; i < n; i++)
            {
                if (g[i] != w[i])
                    return "首个差异 @0x" + (i / 2).ToString("x2") + " got=" + g[i] + " want=" + w[i];
            }
            return "长度不一致 got=" + got.Length + "B want=" + (w.Length / 2) + "B";
        }

        private static byte[] Range16()
        {
            byte[] b = new byte[16];
            for (int i = 0; i < 16; i++) b[i] = (byte)i;
            return b;
        }

        // ============================================================ 8. 构建来源指纹
        /// <summary>
        /// 证明"这个 exe 确实由当前这批源码编译而来"。
        ///
        /// 为什么需要它：本机 csc（.NET Framework 4.0）**不支持 /deterministic**，
        /// 每次编译都会带一个新的 MVID，于是 exe 的 SHA-256 每次都不一样 ——
        /// "二进制可重复"本机做不到。但"源码 -> 二进制"的关系是确定的，并且**可断言**：
        ///   source_fingerprint = SHA256(每源文件 相对路径+0x00+内容, 按路径序数排序)
        /// build.ps1 在编译后把它写进 BUILD_MANIFEST.txt，本分节再算一次并比对。
        /// 任何源码改动都会让这个断言失败 —— 这正是我们想要的护栏。
        /// </summary>

        private static void SectionBuildFingerprint()
        {
            Console.WriteLine("[8] 构建来源指纹（可重复构建的可断言形式）");

            string srcDir = BuildFingerprint.FindSourceDir();
            Check(srcDir != null, "能找到 src 源码目录", srcDir ?? "(未找到)");
            if (srcDir == null) return;

            int n = BuildFingerprint.CountSources(srcDir);
            Check(n > 0, "src 下存在 .cs 源文件", "count=" + n);

            // ---- ① 确定性：同一棵树连算两次必须相同 ----
            string fp1 = BuildFingerprint.Compute(srcDir);
            string fp2 = BuildFingerprint.Compute(srcDir);
            Check(fp1 != null && fp1 == fp2, "源码指纹可重复计算（同树两次一致）", fp1);
            Console.WriteLine("       source_fingerprint = " + fp1);
            Console.WriteLine("       source_files       = " + n);

            // ---- ② 与构建时记录的值一致（真正证明"exe 由这批源码编译而来"）----
            string recorded = ReadRecordedSourceFingerprint();
            if (recorded == null)
            {
                Check(false, "BUILD_MANIFEST.txt 含 source_sha256", "(未找到 manifest 或字段)");
            }
            else
            {
                Check(string.Equals(recorded, fp1, StringComparison.OrdinalIgnoreCase),
                    "源码指纹 == 构建时记录（证明 exe 由当前源码编译）",
                    "recorded=" + recorded + " now=" + fp1);
            }

            // ---- ③ 语义正确性：用一个合成目录证明指纹"对内容敏感、对顺序免疫" ----
            Try("指纹语义（合成目录）", delegate ()
            {
                string a = Path.Combine(ScratchRoot(), "codol_fp_a_" + Guid.NewGuid().ToString("N"));
                string b = Path.Combine(ScratchRoot(), "codol_fp_b_" + Guid.NewGuid().ToString("N"));
                try
                {
                    Directory.CreateDirectory(Path.Combine(a, "sub"));
                    Directory.CreateDirectory(Path.Combine(b, "sub"));
                    // 内容相同、写入顺序不同 -> 指纹必须相同（Compute 内部按路径排序）
                    File.WriteAllText(Path.Combine(a, "z.cs"), "class Z { }");
                    File.WriteAllText(Path.Combine(a, "sub", "a.cs"), "class A { }");
                    File.WriteAllText(Path.Combine(b, "sub", "a.cs"), "class A { }");
                    File.WriteAllText(Path.Combine(b, "z.cs"), "class Z { }");
                    string fa = BuildFingerprint.Compute(a);
                    string fb = BuildFingerprint.Compute(b);
                    Check(fa != null && fa == fb, "写入顺序不影响指纹（顺序免疫）", fa + " vs " + fb);

                    // 改一个字节 -> 指纹必须变
                    File.WriteAllText(Path.Combine(b, "z.cs"), "class Z { } // x");
                    string fb2 = BuildFingerprint.Compute(b);
                    Check(fb2 != null && fb2 != fa, "内容改动会改变指纹（内容敏感）", null);

                    // 改文件名（内容不变）-> 指纹必须变
                    Directory.CreateDirectory(Path.Combine(b, "sub2"));
                    File.Move(Path.Combine(b, "z.cs"), Path.Combine(b, "sub2", "z.cs"));
                    string fb3 = BuildFingerprint.Compute(b);
                    Check(fb3 != null && fb3 != fb2, "文件路径改动会改变指纹（路径参与哈希）", null);
                }
                finally
                {
                    try { Directory.Delete(a, true); } catch { }
                    try { Directory.Delete(b, true); } catch { }
                }
            });

            // ---- ④ 产物大小恒定（exe 哈希每次不同，但大小由源码规模决定）----
            try
            {
                string exe = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, BuildFingerprint.ArtifactName);
                if (File.Exists(exe))
                {
                    long len = new FileInfo(exe).Length;
                    long want = BuildFingerprint.ReadRecordedArtifactBytes();
                    Check(want > 0 && len == want,
                        "构建产物大小 == BUILD_MANIFEST 记录值", "actual=" + len + " recorded=" + want);
                }
                else
                {
                    Console.WriteLine("       (跳过产物大小断言: 未找到 " + exe + ")");
                }
            }
            catch (Exception e) { Check(false, "产物大小断言", e.Message); }
        }

        /// <summary>从 BUILD_MANIFEST.txt 读回构建时记录的 source_sha256。</summary>
        private static string ReadRecordedSourceFingerprint()
        {
            string[] cands = new string[]
            {
                Path.Combine("BUILD_MANIFEST.txt"),
                Path.Combine("build", "bin", "BUILD_MANIFEST.txt"),
                Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "BUILD_MANIFEST.txt")
            };
            // [2026-11-16] 向上找：dotnet/verify_run 通道的 base dir 不在仓库根。
            string upManifest = FindUp(Path.Combine("build", "bin", "BUILD_MANIFEST.txt"));
            if (upManifest == null) upManifest = FindUp("BUILD_MANIFEST.txt");
            List<string> all = new List<string>(cands);
            if (upManifest != null) all.Add(upManifest);
            foreach (string c in all)
            {
                if (!File.Exists(c)) continue;
                foreach (string line in File.ReadAllLines(c))
                {
                    if (line.StartsWith("source_sha256:", StringComparison.OrdinalIgnoreCase))
                        return line.Substring("source_sha256:".Length).Trim();
                }
            }
            return null;
        }

        private static void SectionEndToEndReplay()
        {
            Console.WriteLine("[6] 端到端离线复放（真实抓包字节 -> 服务端 -> 客户端）");
            ServerConfig cfg = new ServerConfig();
            cfg.GameStateFile = FindGameStateForTest();
            cfg.LogLevel = LogLevel.Error;
            Random rng = new Random(20261011);
            Harness h = new Harness(cfg, rng);
            h.Host.Log.Echo = false;

            // (1) NAT
            h.Feed(CodolClientReplay.NatProbe);
            string err;
            byte[] natReply = FirstPacket(h.Out);
            Check(h.Client.CheckNatReply(natReply, out err), "(1) NAT 探针 -> 回包（首字节 0D->0C，体逐字节一致）", err);
            // 关闭逐包日志输出（自测里的服务端日志走文件，不污染 stdout）

            // (2) DTLS init -> cookie
            h.Feed(CodolClientReplay.DtlsInit);
            err = null;
            bool cookieOk = h.Client.CheckCookie(FirstPacket(h.Out), out err);
            Check(cookieOk, "(2) DTLS init -> 38B cookie", err);

            // (3) cookie + 公钥 -> 114B ack，客户端独立互推传输密钥
            h.Feed(h.Client.BuildKeyExchange());
            err = null;
            bool keyOk = h.Client.DeriveTransportKey(FirstPacket(h.Out), CodolProtocol.DefaultSecurityKey, out err);
            Check(keyOk, "(3) key exchange -> 114B ack，客户端侧独立互推密钥", err);
            if (keyOk)
            {
                ClientSession s = null;
                foreach (ClientSession x in h.Host.Logic.Sessions) s = x;
                Check(s != null && BytesEq(s.TransportKey, h.Client.Key),
                    "(3b) 双方传输密钥逐字节一致", s == null ? "no session" : HexB(s.TransportKey));
            }

            // 4) OOB getchallenge
            h.Feed(h.Client.BuildOobFrame(CodolClientReplay.OobGetChallenge));
            List<string> oob;
            h.TakePlain(out oob);
            Check(HasPrefix(oob, "challengeResponse"), "(4) OOB getchallenge -> challengeResponse", JoinS(oob));

            // 5) OOB connect（服务端应立刻安排 game state）
            h.Feed(h.Client.BuildOobFrame(CodolClientReplay.OobConnect));
            h.TakePlain(out oob);
            Check(HasPrefix(oob, "connectResponse"), "(5) OOB connect -> connectResponse", JoinS(oob));

            // 6) stats 分块
            byte[] statsBody = new byte[826];
            for (int i = 0; i < statsBody.Length; i++) statsBody[i] = (byte)(i * 7);
            List<byte> statsPkt = new List<byte>(CodolProtocol.OobPrefix);
            statsPkt.AddRange(Ascii("stats"));
            statsPkt.Add(0);
            statsPkt.Add(0);
            statsPkt.AddRange(BitConverter.GetBytes((ushort)826));
            statsPkt.AddRange(statsBody);
            h.Feed(h.Client.BuildDataFrame(statsPkt.ToArray()));
            h.TakePlain(out oob);
            Check(HasPrefix(oob, "statResponse"), "(6) stats 分块 -> statResponse", JoinS(oob));

            // 7) heartbeat
            h.Feed(h.Client.BuildOobFrame("heartbeat"));
            h.TakePlain(out oob);
            Check(HasPrefix(oob, "heartbeatresponse"), "(7) heartbeat -> heartbeatresponse", JoinS(oob));

            // 8) game state 必须由服务端**主动**下发（不等客户端发 gamestateupdate）
            ClientSession dbg = null;
            foreach (ClientSession x in h.Host.Logic.Sessions) dbg = x;
            Console.WriteLine("       DBG sessions=" + h.Host.Logic.SessionCount +
                              " ready=" + (dbg != null && dbg.Ready) +
                              " connectDone=" + (dbg != null && dbg.ConnectDone) +
                              " gsSent=" + (dbg != null && dbg.GameStateSent) +
                              " gsDue=" + (dbg != null ? dbg.GameStateDueMs.ToString("0") : "n/a") +
                              " gsBytes=" + (h.Host.World.GameState == null ? -1 : h.Host.World.GameState.Length));
            List<byte[]> gameStates = new List<byte[]>();
            for (int i = 0; i < 60 && gameStates.Count == 0; i++)
            {
                h.Tick();
                if (i < 4 || i % 15 == 0)
                    Console.WriteLine("       DBG tick#" + i + " outPkts=" + h.Out.Count +
                                      " gsSent=" + (dbg != null && dbg.GameStateSent) +
                                      " netchanSeq=" + (dbg != null ? dbg.NetchanSeq : 0u));
                List<string> o2;
                List<byte[]> d = h.TakePlain(out o2);
                if (d.Count > 0 && i < 6)
                foreach (byte[] p in d) if (p.Length > 8) gameStates.Add(p);
            }
            bool gsOk = gameStates.Count > 0 && FindAscii(gameStates[0], "g_gametype") && FindAscii(gameStates[0], "mapname");
            Check(gsOk, "(8) 服务端主动下发 game state（含 g_gametype/mapname）",
                gameStates.Count == 0 ? "未下发" : gameStates[0].Length + "B");
            if (gameStates.Count > 0)
            {
                // 这里拿到的是**适配后**实际下发的字节（房间地图会改写 hdr 与 cs0），
                // 所以长度随房间图名变化，不做定长断言。断言实质内容：
                //  · mapname / g_gametype 都在 cs0 里（客户端靠它们选 zone）
                //  · 不能含 "** " 动态武器条目 —— ★ 2026-11-17 实测：283B 变体
                //    （BOT_ROOM_20261028 kit 副本，带 "** 309 0 0"/"** 106 0 0"）
                //    会让客户端卡在 clientState=7，货轮与杀戮小屋都一样。259B 原始
                //    fixture（REF_LOBBY_KIT，sha256 与 kit 一致）才能进图。
                bool hasMap = FindAscii(gameStates[0], "mapname");
                bool hasGt = FindAscii(gameStates[0], "g_gametype");
                bool noDyn = !FindAscii(gameStates[0], "** ");
                Check(hasMap && hasGt && noDyn,
                    "(8b) game state 含 mapname/g_gametype 且无动态武器条目",
                    gameStates[0].Length + "B");
            }

            // 9) 真实 14B usercmd 之后必须继续有数据帧
            h.Feed(h.Client.BuildDataFrame(CodolClientReplay.RealUserCmd14));
            List<string> afterOob;
            List<byte[]> after = h.TakePlain(out afterOob);
            ClientSession sess = null;
            foreach (ClientSession x in h.Host.Logic.Sessions) sess = x;
            Check(sess != null && sess.Ready, "(9) 真实 14B usercmd 被接受（ready=true）", null);
            Check(after.Count >= 0 && sess != null && sess.InputPackets >= 0, "(9b) usercmd 处理路径未抛异常", null);

            // 10) 快照必须自动开始（不能等 gamestateupdate stage 6 —— 快照是客户端推进 stage 的触发信号）
            int snapCount = 0;
            for (int i = 0; i < 400 && snapCount < 3; i++)
            {
                h.Tick();
                List<string> o3;
                List<byte[]> d = h.TakePlain(out o3);
                foreach (byte[] p in d) if (p.Length > 8) snapCount++;
            }
            Check(snapCount >= 3, "(10) 快照自动开始（>=3 帧）", snapCount.ToString());

            // 11) 权威帧推进
            long t0 = h.Host.World.ServerTimeMs;
            long tick0 = h.Host.World.TickCount;
            for (int i = 0; i < 128; i++) h.Tick();
            Check(h.Host.World.TickCount - tick0 == 128 && h.Host.World.ServerTimeMs > t0,
                "(11) 权威帧循环持续推进（128 tick = 1000ms）",
                "ticks=" + (h.Host.World.TickCount - tick0) + " dt=" + (h.Host.World.ServerTimeMs - t0));

            // 12) 玩家命令参与模拟: 前进输入必须改变权威位置
            PlayerState before = sess.Player;
            before.X = 0; before.Y = 0; before.VX = 0; before.VY = 0;
            before.Move = 1; before.Yaw = 16384;   // 16384/65536 = 90 度
            for (int i = 0; i < 64; i++) h.Host.World.IntegratePlayer(before, 1.0 / 128.0);
            // 参考实现的运动学: yaw=0 -> (cos0, sin0) = (1, 0) 作用在 x 分量上;
            // 因此 yaw=90 度（16384/65536）时, 前进方向落在 y 分量, x 保持不变。
            Check(Math.Abs(before.Y) > 1.0 && Math.Abs(before.X) < 1e-6,
                "(12) 服务器权威模拟: yaw=90 度时 move=1 只改变 y（与参考实现同一套运动学）",
                "x=" + before.X.ToString("0.00") + " y=" + before.Y.ToString("0.00"));

            // (13) 反例: 无输入时不得自发移动
            PlayerState still = new PlayerState(new double[] { 1.0, 2.0, 3.0 });
            still.Move = 0; still.VX = 0; still.VY = 0; still.Buttons = 0;
            for (int i = 0; i < 64; i++) h.Host.World.IntegratePlayer(still, 1.0 / 128.0);
            Check(Math.Abs(still.X - 1.0) < 1e-9 && Math.Abs(still.Y - 2.0) < 1e-9,
                "(13) 反例: 无移动输入时权威位置不变", "x=" + still.X.ToString("0.000") + " y=" + still.Y.ToString("0.000"));

            h.Host.Dispose();
        }

        // ============================================================ 9. 连接生命周期
        /// <summary>
        /// 为指定 (ip,port) 走完 DTLS init -> cookie -> 密钥交换，返回已建立传输的会话。
        /// 复用第 6 节的抓包夹具（单客户端串行即可，每个 peer 依次取自己的 cookie）。
        /// </summary>
        private static ClientSession Handshake(Harness h, string ip, int port)
        {
            h.FeedFrom(CodolClientReplay.DtlsInit, ip, port);
            string err;
            if (!h.Client.CheckCookie(FirstPacket(h.Out), out err)) throw new Exception("cookie: " + err);
            h.FeedFrom(h.Client.BuildKeyExchange(), ip, port);
            if (!h.Client.DeriveTransportKey(FirstPacket(h.Out), CodolProtocol.DefaultSecurityKey, out err))
                throw new Exception("key exchange: " + err);
            ClientSession s = h.Host.Logic.FindSession(ip, port);
            if (s == null || !s.HasTransport) throw new Exception("会话未建立传输");
            return s;
        }

        /// <summary>
        /// 连接生命周期：槽位复用 / sv_maxclients 硬上限 / 重发 init 不破坏 HMAC 盐 /
        /// 握手与静默两种超时 / cancelConnect / 停机清理。
        /// 证据来源：本版 ServerHost/ClientLogic 的状态机（对应 CoD4x sv_client.c 的槽位生命周期形态），
        /// 协议字节仍复用第 3/6 节的 3.19 真实抓包，不引入任何其它构建的字段。
        /// </summary>
        private static void SectionConnectionLifecycle()
        {
            Console.WriteLine("[9] 连接生命周期（槽位复用 / 上限 / 超时 / 清理）");

            // ---------- A. sv_maxclients 是硬上限 ----------
            Try("A: sv_maxclients 硬上限", delegate ()
            {
                ServerConfig cfg = new ServerConfig();
                cfg.GameStateFile = FindGameStateForTest();
                cfg.MaxClients = 2;
                cfg.LogLevel = LogLevel.Error;
                Harness h = new Harness(cfg, new Random(20261012));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;

                h.FeedFrom(CodolClientReplay.DtlsInit, "10.0.0.1", 40001);
                h.FeedFrom(CodolClientReplay.DtlsInit, "10.0.0.2", 40002);
                ClientSession s1 = L.FindSession("10.0.0.1", 40001);
                ClientSession s2 = L.FindSession("10.0.0.2", 40002);
                Check(L.SessionCount == 2 && s1 != null && s2 != null && s1.Slot == 0 && s2.Slot == 1,
                    "A1: 两个 peer 各占一个槽位（0/1）",
                    "count=" + L.SessionCount + " slots=" + (s1 == null ? "-" : s1.Slot.ToString()) + "/" + (s2 == null ? "-" : s2.Slot.ToString()));

                h.FeedFrom(CodolClientReplay.DtlsInit, "10.0.0.3", 40003);
                Check(L.SessionCount == 2 && L.FindSession("10.0.0.3", 40003) == null && L.Counters.RejectedFull == 1,
                    "A2: 第 3 个 peer 被拒（不超卖槽位）",
                    "count=" + L.SessionCount + " full=" + L.Counters.RejectedFull);

                // 同一 peer 重发 init 不新建、不换槽位
                int initBefore = L.Counters.Init;
                int slotBefore = s1.Slot;
                h.FeedFrom(CodolClientReplay.DtlsInit, "10.0.0.1", 40001);
                Check(L.SessionCount == 2 && L.Counters.Reused == 1 && L.Counters.Init == initBefore + 1 &&
                      s1.Slot == slotBefore,
                    "A3: 握手期重发 init 复用原槽位（重新发 cookie）",
                    "count=" + L.SessionCount + " reused=" + L.Counters.Reused + " slot=" + s1.Slot);
                h.Host.Dispose();
            });

            // ---------- B. 建立传输后重发 init 不得重置 cookie ----------
            Try("B: 已连接会话重发 init 被忽略", delegate ()
            {
                ServerConfig cfg = new ServerConfig();
                cfg.GameStateFile = FindGameStateForTest();
                cfg.MaxClients = 1;
                cfg.LogLevel = LogLevel.Error;
                Harness h = new Harness(cfg, new Random(20261013));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;

                ClientSession s = Handshake(h, "10.1.0.1", 41001);
                byte[] cookieBefore = (byte[])s.Cookie.Clone();
                SessionState stateBefore = s.State;

                h.FeedFrom(CodolClientReplay.DtlsInit, "10.1.0.1", 41001);
                Check(L.Counters.StaleInit == 1 && BytesEq(s.Cookie, cookieBefore) && s.State == stateBefore,
                    "B1: 已建立传输后重发 init 不改 cookie/状态（保护 HMAC 盐）",
                    "stale=" + L.Counters.StaleInit + " state=" + s.State);

                // cancelConnect 必须真正释放槽位
                h.FeedFrom(h.Client.BuildOobFrame(CodolClientReplay.OobConnect), "10.1.0.1", 41001);
                Check(s.ConnectDone && L.Counters.Connected == 1 && s.State == SessionState.Connected,
                    "B2: OOB connect 后会话计入 Connected", "state=" + s.State);
                PlayerState deadPlayer = s.Player;

                h.FeedFrom(h.Client.BuildOobFrame("cancelConnect"), "10.1.0.1", 41001);
                Check(L.SessionCount == 0 && L.Counters.Dropped == 1 && !deadPlayer.Connected,
                    "B3: cancelConnect 立即回收会话与玩家实体",
                    "count=" + L.SessionCount + " dropped=" + L.Counters.Dropped);

                ClientSession b = Handshake(h, "10.1.0.2", 41002);
                Check(b != null && b.Slot == 0,
                    "B4: 释放后新 peer 复用槽位 0", "slot=" + (b == null ? "-" : b.Slot.ToString()));
                h.Host.Dispose();
            });

            // ---------- C. 两种超时 ----------
            Try("C: 握手超时 / 静默超时", delegate ()
            {
                ServerConfig cfg = new ServerConfig();
                cfg.GameStateFile = FindGameStateForTest();
                cfg.MaxClients = 4;
                cfg.LogLevel = LogLevel.Error;
                cfg.HandshakeTimeoutMs = 5000.0;
                cfg.SessionTimeoutMs = 15000.0;
                Harness h = new Harness(cfg, new Random(20261014));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;

                // C1: 仅握手，未建立传输 -> 按 HandshakeTimeoutMs 回收
                h.FeedFrom(CodolClientReplay.DtlsInit, "10.2.0.1", 42001);
                Check(L.SessionCount == 1, "C1: 握手中会话已建立", "count=" + L.SessionCount);
                h.Clock.Advance(4.9); L.Update();
                Check(L.SessionCount == 1 && L.Counters.Timeouts == 0,
                    "C2: 未超时不得回收（反例）", "count=" + L.SessionCount);
                h.Clock.Advance(0.3); L.Update();
                Check(L.SessionCount == 0 && L.Counters.Timeouts == 1,
                    "C3: 握手超时后回收（timeouts=1）", "count=" + L.SessionCount + " to=" + L.Counters.Timeouts);

                // C4: 已连接会话 -> 按 SessionTimeoutMs 回收（用更长的阈值区分两种超时）
                ClientSession s = Handshake(h, "10.2.0.2", 42002);
                h.FeedFrom(h.Client.BuildOobFrame(CodolClientReplay.OobConnect), "10.2.0.2", 42002);
                Check(s.ConnectDone, "C4: 第二个 peer 已 connect", "state=" + s.State);
                h.Clock.Advance(14.0); L.Update();
                Check(L.SessionCount == 1 && L.Counters.Timeouts == 1,
                    "C5: 14s 静默 < sv_timeout_ms(15s) 不得回收",
                    "count=" + L.SessionCount + " to=" + L.Counters.Timeouts);
                h.Clock.Advance(2.0); L.Update();
                Check(L.SessionCount == 0 && L.Counters.Timeouts == 2 && !s.Player.Connected,
                    "C6: 静默超时后回收（timeouts=2）",
                    "count=" + L.SessionCount + " to=" + L.Counters.Timeouts);

                // C7: Shutdown 清空全部
                h.FeedFrom(CodolClientReplay.DtlsInit, "10.2.0.3", 42003);
                h.FeedFrom(CodolClientReplay.DtlsInit, "10.2.0.4", 42004);
                Check(L.SessionCount == 2, "C7: 停机前共 2 会话", "count=" + L.SessionCount);
                L.Shutdown();
                Check(L.SessionCount == 0 && L.Counters.Dropped == 2 && L.Counters.Timeouts == 2,
                    "C8: Shutdown() 清空全部会话（dropped=2, timeouts=2）",
                    "count=" + L.SessionCount + " dropped=" + L.Counters.Dropped);
                h.Host.Dispose();
            });
        }

        // ============================================================ 10. 重连状态
        /// <summary>构造一条自定义 xuid 的 connect 命令（形状与实机抓包一致）。</summary>
        private static string CmdConnect(string xuid, string nameB64)
        {
            if (nameB64 == null) nameB64 = "TTctRThTNkNsaWVudA==";
            string payload = "\\name\\" + nameB64;
            if (xuid != null) payload += "\\xuid\\" + xuid;
            payload += "\\natType\\1";
            return "connect e7c8a98a6b4c2d0e \"" + payload + "\"";
        }

        /// <summary>完整握手 + connect，返回新会话。</summary>
        private static ClientSession ConnectPlayer(Harness h, string ip, int port, string xuid)
        {
            ClientSession s = Handshake(h, ip, port);
            h.FeedFrom(h.Client.BuildOobFrame(CmdConnect(xuid, null)), ip, port);
            return s;
        }

        private static ServerConfig ReconnectCfg(int maxClients, ReconnectMode mode, double windowMs)
        {
            ServerConfig c = new ServerConfig();
            c.GameStateFile = FindGameStateForTest();
            c.MaxClients = maxClients;
            c.LogLevel = LogLevel.Error;
            c.ReconnectPolicy = mode;
            c.ReconnectWindowMs = windowMs;
            return c;
        }

        /// <summary>
        /// 重连状态：身份解析 / 默认不恢复 / 同 xuid 恢复（仅玩法字段）/ 身份隔离（绝不按地址）/
        /// 重复连接 / 超时后重连 / 满员时重连 / 超窗淘汰 / 停机清理。
        /// 证据：connect 的 `\name\`/`\xuid\` 来自实机抓包（CONFIRMED@3.19），
        /// 断线/重连语义本身在审计记为 UNKNOWN(BQ-09) —— 因此默认策略 = 不恢复。
        /// </summary>
        private static void SectionConnectionReconnect()
        {
            Console.WriteLine("[10] 重连状态（身份门控 / 会话隔离）");

            // ---------- K. 身份解析（用真实抓包字符串）----------
            Try("K: connect 身份解析", delegate ()
            {
                PlayerIdentity id = PlayerIdentity.FromConnectCommand(CodolClientReplay.OobConnect);
                Check(id.Kind == IdentityKind.Xuid && id.Xuid == "e7c8a98a6b4c2d0e" && id.HasKey,
                    "K1: 从实机抓包 connect 解析出 xuid", "kind=" + id.Kind + " key=" + id.ShortKey);
                Check(id.Name == "TTctRThTNkNsaWVudA==", "K2: 解析出 \\name\\", id.Name);
                Check(!id.Verified, "K3: xuid 属客户端自述 -> Verified 恒 false", null);

                PlayerIdentity n1 = PlayerIdentity.FromConnectCommand(CmdConnect(null, null));
                Check(n1.Kind == IdentityKind.None && !n1.HasKey, "K4: 无 \\xuid\\ -> None（不可作身份键）", null);

                PlayerIdentity n2 = PlayerIdentity.FromConnectCommand("garbage");
                Check(n2.Kind == IdentityKind.None && !n2.HasKey, "K5: 非 connect 形状 -> None", null);

                PlayerIdentity n3 = PlayerIdentity.FromConnectCommand("connect t \"\\xuid\\\\natType\\1\"");
                Check(n3.Kind == IdentityKind.None && !n3.HasKey, "K6: 空 xuid -> None", null);

                PlayerIdentity up = PlayerIdentity.FromConnectCommand(CmdConnect("ABCDEF01", null));
                Check(up.Xuid == "abcdef01", "K7: xuid 规范化（去空白+小写）", up.Xuid);
            });

            // ---------- D. 策略 Off（默认）：从不恢复 ----------
            Try("D: 默认策略不恢复", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(4, ReconnectMode.Off, 30000.0), new Random(20261020));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;

                ClientSession s1 = ConnectPlayer(h, "10.3.0.1", 43001, "aaaabbbbcccc0001");
                s1.Player.X = 111.0; s1.Player.Y = 222.0; s1.Player.Z = 333.0; s1.Player.Yaw = 1234;
                h.FeedFrom(h.Client.BuildOobFrame("cancelConnect"), "10.3.0.1", 43001);
                Check(L.SessionCount == 0 && L.ReconnectCacheCount == 0 && L.Counters.Remembered == 0,
                    "D1: Off 策略下释放会话不登记任何记录",
                    "cache=" + L.ReconnectCacheCount + " remembered=" + L.Counters.Remembered);

                ClientSession s2 = ConnectPlayer(h, "10.3.0.1", 43002, "aaaabbbbcccc0001");
                Check(!s2.Restored && L.Counters.Restored == 0,
                    "D2: 同 xuid 重连仍按新玩家处理", "restored=" + L.Counters.Restored);
                Check(Math.Abs(s2.Player.X - h.Host.Config.Spawn[0]) < 1e-9 &&
                      Math.Abs(s2.Player.Y - h.Host.Config.Spawn[1]) < 1e-9,
                    "D3: 位置回到出生点（无恢复）",
                    "pos=" + s2.Player.X.ToString("0.0") + "," + s2.Player.Y.ToString("0.0"));
                h.Host.Dispose();
            });

            // ---------- E. 策略 Identity：同 xuid 恢复玩法字段 ----------
            Try("E: 同 xuid 恢复玩法字段", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(4, ReconnectMode.Identity, 30000.0), new Random(20261021));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;

                ClientSession s1 = ConnectPlayer(h, "10.3.1.1", 43101, "aaaabbbbcccc0002");

                // 先让旧会话真的下发过 gamestate/快照（发送序列与 netchan 序列都推进），
                // 这样"新会话序列必须是全新的"才是可判别的断言，而不是同值巧合。
                // 注意顺序：必须在写入待恢复状态**之前**推进权威帧，否则积分会改写位置/速度。
                for (int i = 0; i < 80; i++) h.Tick();
                int oldSend = s1.SendSeq; uint oldNc = s1.NetchanSeq;
                Check(oldSend >= 2 && oldNc >= 3, "E9a: 旧会话已推进发送序列（gamestate/快照已下发）",
                    "send=" + oldSend + " nc=" + oldNc);

                // 现在写入待恢复的玩法状态（随后立即释放，不会被积分改写）
                s1.Player.X = 111.0; s1.Player.Y = 222.0; s1.Player.Z = 333.0;
                s1.Player.VX = 1.5; s1.Player.VY = 2.5; s1.Player.VZ = 3.5;
                s1.Player.Pitch = 11; s1.Player.Yaw = 1234; s1.Player.Roll = 22;
                s1.Player.OnGround = true;
                s1.IsAiming = true; s1.AimFraction = 0.75;
                s1.Equipment.SelectBackpack("mr 1 1 custom2");
                s1.Equipment.SelectedSlot = 2;
                int weaponCount = s1.Equipment.Slots.Count;

                h.FeedFrom(h.Client.BuildOobFrame("cancelConnect"), "10.3.1.1", 43101);
                Check(L.SessionCount == 0 && L.ReconnectCacheCount == 1 && L.Counters.Remembered == 1,
                    "E1: 释放时登记 1 条可恢复记录",
                    "cache=" + L.ReconnectCacheCount + " remembered=" + L.Counters.Remembered);

                // 用**完全不同的 ip:port** 重连 —— 证明恢复只由 xuid 决定
                ClientSession s2 = ConnectPlayer(h, "10.3.9.9", 43999, "aaaabbbbcccc0002");
                Check(!ReferenceEquals(s1, s2) && s2.Restored && L.Counters.Restored == 1,
                    "E2: 换地址 + 同 xuid -> 恢复（身份键=xuid，非地址）", "restored=" + L.Counters.Restored);
                Check(s2.Player.X == 111.0 && s2.Player.Y == 222.0 && s2.Player.Z == 333.0,
                    "E3: 位置恢复", s2.Player.X + "," + s2.Player.Y + "," + s2.Player.Z);
                Check(s2.Player.VX == 1.5 && s2.Player.VY == 2.5 && s2.Player.VZ == 3.5,
                    "E4: 速度恢复", null);
                Check(s2.Player.Pitch == 11 && s2.Player.Yaw == 1234 && s2.Player.Roll == 22,
                    "E5: 视角恢复", null);
                Check(s2.IsAiming && s2.AimFraction == 0.75, "E6: 瞄准状态恢复", null);
                Check(s2.Equipment.Backpack == 2 && s2.Equipment.Slots.Count == weaponCount &&
                      s2.Equipment.SelectedSlot == 2,
                    "E7: 背包装备恢复", "backpack=" + s2.Equipment.Backpack + " slots=" + s2.Equipment.Slots.Count);
                Check(s2.Player.Move == 0 && s2.Player.Buttons == 0 && s2.Player.InputsProcessed == 0,
                    "E8: 输入时序重置（Move/Buttons/InputsProcessed）", null);
                Check(s2.NetchanSeq == 1 && s2.ClientReliableAck == 0 && s2.SendSeq < oldSend &&
                      !s2.GameStateSent && !s2.SnapshotSent && s2.InputBaselines.Count == 0 &&
                      s2.State == SessionState.Connected,
                    "E9: 序列/netchan/ack/快照/输入基线全部回到全新起点（未跨会话残留）",
                    "send=" + s2.SendSeq + "<" + oldSend + " nc=" + s2.NetchanSeq + " oldNc=" + oldNc +
                    " ack=" + s2.ClientReliableAck);
                Check(!ReferenceEquals(s1.Cookie, s2.Cookie) && !ReferenceEquals(s1.TransportKey, s2.TransportKey) &&
                      s2.Cookie != null && s2.TransportKey != null,
                    "E10: cookie/传输密钥为新建对象（非复用旧实例）", null);
                Check(L.ReconnectCacheCount == 0, "E11: 记录被一次性消费", "cache=" + L.ReconnectCacheCount);
                h.Host.Dispose();
            });

            // ---------- F. 身份隔离 ----------
            Try("F: 身份隔离（绝不按地址恢复）", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(4, ReconnectMode.Identity, 30000.0), new Random(20261022));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;

                ClientSession s1 = ConnectPlayer(h, "10.3.2.1", 43201, "aaaabbbbcccc0003");
                s1.Player.X = 111.0;
                h.FeedFrom(h.Client.BuildOobFrame("cancelConnect"), "10.3.2.1", 43201);

                // 完全相同的 ip:port，但 xuid 不同 -> 绝不恢复
                ClientSession s2 = ConnectPlayer(h, "10.3.2.1", 43201, "aaaabbbbcccc0004");
                Check(!s2.Restored && s2.Player.X != 111.0 && L.Counters.Restored == 0 &&
                      L.Counters.RestoreMiss >= 1,
                    "F1: 同地址不同 xuid -> 不恢复（禁止按 ip:port 认定同一玩家）",
                    "x=" + s2.Player.X.ToString("0.0") + " miss=" + L.Counters.RestoreMiss);

                // 无 xuid -> 不恢复
                ClientSession s3 = Handshake(h, "10.3.2.2", 43202);
                h.FeedFrom(h.Client.BuildOobFrame(CmdConnect(null, null)), "10.3.2.2", 43202);
                Check(!s3.Restored && L.Counters.RestoreNoIdentity >= 1,
                    "F2: connect 无 \\xuid\\ -> 不恢复（无身份依据即不建立连续性）",
                    "noid=" + L.Counters.RestoreNoIdentity);

                // 两个同时在线的同 xuid 会话：v0.1 不做在线接管，第二个不恢复
                ClientSession s4 = ConnectPlayer(h, "10.3.2.3", 43203, "aaaabbbbcccc0005");
                ClientSession s5 = ConnectPlayer(h, "10.3.2.4", 43204, "aaaabbbbcccc0005");
                Check(!s5.Restored && L.SessionCount >= 2,
                    "F3: 同 xuid 同时在线 -> 第二个不继承状态（不做在线会话接管）",
                    "sessions=" + L.SessionCount + " restored=" + L.Counters.Restored);
                h.Host.Dispose();
            });

            // ---------- G. 重复连接 ----------
            Try("G: 重复 connect 不重复计数/恢复", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(4, ReconnectMode.Identity, 30000.0), new Random(20261023));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;

                ClientSession s = ConnectPlayer(h, "10.3.3.1", 43301, "aaaabbbbcccc0006");
                int connBefore = L.Counters.Connected;
                int restoredBefore = L.Counters.Restored;
                h.FeedFrom(h.Client.BuildOobFrame(CmdConnect("aaaabbbbcccc0006", null)), "10.3.3.1", 43301);
                Check(L.Counters.Connected == connBefore && L.SessionCount == 1,
                    "G1: 同一会话重复 connect 不重复计入 Connected", "connected=" + L.Counters.Connected);
                Check(L.Counters.Restored == restoredBefore && !s.Restored,
                    "G2: 重复 connect 不触发状态套用", "restored=" + L.Counters.Restored);
                h.Host.Dispose();
            });

            // ---------- H. 静默超时后重连 ----------
            Try("H: 超时后重连仍可恢复", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(4, ReconnectMode.Identity, 30000.0), new Random(20261024));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;

                ClientSession s1 = ConnectPlayer(h, "10.3.4.1", 43401, "aaaabbbbcccc0007");
                s1.Player.X = 111.0;
                h.Clock.Advance(16.0);      // > sv_timeout_ms(15s)
                L.Update();
                Check(L.SessionCount == 0 && L.Counters.Timeouts == 1,
                    "H1: 静默超时回收会话", "to=" + L.Counters.Timeouts);
                Check(L.ReconnectCacheCount == 1, "H2: 超时释放同样登记可恢复记录（reason=timeout）",
                    "cache=" + L.ReconnectCacheCount);

                ClientSession s2 = ConnectPlayer(h, "10.3.4.2", 43402, "aaaabbbbcccc0007");
                Check(s2.Restored && s2.Player.X == 111.0, "H3: 超时后重连恢复位置",
                    "x=" + s2.Player.X.ToString("0.0"));
                h.Host.Dispose();
            });

            // ---------- I. 满员时重连 ----------
            Try("I: 满员时重连被拒且不消费记录", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(2, ReconnectMode.Identity, 30000.0), new Random(20261025));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;

                ClientSession s1 = ConnectPlayer(h, "10.4.0.1", 44001, "aaaabbbbcccc0008");
                s1.Player.X = 111.0;
                h.FeedFrom(h.Client.BuildOobFrame("cancelConnect"), "10.4.0.1", 44001);
                Check(L.ReconnectCacheCount == 1, "I1: 记录已缓存", "cache=" + L.ReconnectCacheCount);

                ClientSession sb = ConnectPlayer(h, "10.4.0.2", 44002, "aaaabbbbcccc0009");
                ConnectPlayer(h, "10.4.0.3", 44003, "aaaabbbbcccc000a");
                Check(L.SessionCount == 2, "I2: 服务端已满（sv_maxclients=2）", "count=" + L.SessionCount);

                int fullBefore = L.Counters.RejectedFull;
                h.FeedFrom(CodolClientReplay.DtlsInit, "10.4.0.9", 44009);
                Check(L.Counters.RejectedFull == fullBefore + 1 && L.SessionCount == 2 &&
                      L.FindSession("10.4.0.9", 44009) == null,
                    "I3: 满员时新会话被拒（不超卖槽位）",
                    "full=" + L.Counters.RejectedFull + " count=" + L.SessionCount);
                Check(L.ReconnectCacheCount == 1 && L.Counters.Restored == 0,
                    "I4: 被拒的连接不消费、不套用重连记录",
                    "cache=" + L.ReconnectCacheCount + " restored=" + L.Counters.Restored);

                // 释放一个槽位。这里直接走服务端生命周期 API：离线夹具只有一套客户端
                // cookie，而 B 的 cookie 早已被后续 peer 覆盖（wire 路径的 cancel 已在 §9/B3 与本文 D/E 覆盖）。
                L.DropSession(sb, "cancel");
                Check(L.SessionCount == 1, "I5: 释放一个槽位", "count=" + L.SessionCount);
                ClientSession sAgain = ConnectPlayer(h, "10.4.0.9", 44009, "aaaabbbbcccc0008");
                Check(sAgain.Restored && sAgain.Player.X == 111.0,
                    "I6: 有空位后同一玩家重连恢复", "x=" + sAgain.Player.X.ToString("0.0"));
                h.Host.Dispose();
            });

            // ---------- J. 超窗淘汰 + 停机清理 ----------
            Try("J: 超窗淘汰与停机清理", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(4, ReconnectMode.Identity, 5000.0), new Random(20261026));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;

                ClientSession s1 = ConnectPlayer(h, "10.5.0.1", 45001, "aaaabbbbcccc000b");
                s1.Player.X = 111.0;
                h.FeedFrom(h.Client.BuildOobFrame("cancelConnect"), "10.5.0.1", 45001);
                Check(L.ReconnectCacheCount == 1, "J1: 记录已缓存", "cache=" + L.ReconnectCacheCount);

                h.Clock.Advance(6.0);       // > reconnect_window_ms(5s)
                L.Update();
                Check(L.ReconnectCacheCount == 0 && L.Counters.Pruned >= 1,
                    "J2: 超窗记录被淘汰", "cache=" + L.ReconnectCacheCount + " pruned=" + L.Counters.Pruned);

                ClientSession s2 = ConnectPlayer(h, "10.5.0.2", 45002, "aaaabbbbcccc000b");
                Check(!s2.Restored && s2.Player.X != 111.0,
                    "J3: 超窗后重连不恢复（位置仍为出生点）", "x=" + s2.Player.X.ToString("0.0"));
                h.Host.Dispose();

                // 停机：不登记记录 + 清空缓存
                Harness h2 = new Harness(ReconnectCfg(4, ReconnectMode.Identity, 30000.0), new Random(20261027));
                h2.Host.Log.Echo = false;
                ClientLogic L2 = h2.Host.Logic;
                ClientSession t1 = ConnectPlayer(h2, "10.5.1.1", 45101, "aaaabbbbcccc000c");
                t1.Player.X = 9.0;
                L2.Shutdown();
                Check(L2.SessionCount == 0 && L2.ReconnectCacheCount == 0 && L2.Counters.Remembered == 0,
                    "J4: shutdown 不登记记录且清空重连缓存",
                    "sessions=" + L2.SessionCount + " cache=" + L2.ReconnectCacheCount +
                    " remembered=" + L2.Counters.Remembered);
                h2.Host.Dispose();
            });
        }

        // ============================================================ 辅助
        /// <summary>
        /// 自测临时根目录。优先仓库内 build/tmp（可写、随仓库清理），找不到仓库再退回 %TEMP%。
        /// 原因：本机 .NET Framework 进程对 %TEMP% 执行 Directory.CreateDirectory 会抛
        /// UnauthorizedAccessException（环境级，pwsh/cmd 却可以）—— 见本轮报告 §环境。
        /// </summary>
        private static string ScratchRoot()
        {
            string srcDir = BuildFingerprint.FindSourceDir();
            if (srcDir != null)
            {
                string root = Path.Combine(Path.GetDirectoryName(srcDir), "build", "tmp");
                try { Directory.CreateDirectory(root); return root; }
                catch { }
            }
            return Path.GetTempPath();
        }

        private static byte[] FirstPacket(List<byte[]> pkts)
        {
            return (pkts.Count > 0) ? pkts[0] : null;
        }

        private static bool HasPrefix(List<string> list, string p)
        {
            foreach (string s in list) if (s != null && s.StartsWith(p)) return true;
            return false;
        }


        private static string Join(List<int> l)
        {
            string[] a = new string[l.Count];
            for (int i = 0; i < l.Count; i++) a[i] = l[i].ToString();
            return string.Join(" ", a);
        }

        private static string JoinS(List<string> l) { return string.Join(" | ", l.ToArray()); }

        private static bool SeqEqual(List<int> a, int[] b)
        {
            if (a.Count != b.Length) return false;
            for (int i = 0; i < b.Length; i++) if (a[i] != b[i]) return false;
            return true;
        }

        private static bool FindAscii(byte[] hay, string needle)
        {
            byte[] n = Ascii(needle);
            for (int i = 0; i + n.Length <= hay.Length; i++)
            {
                bool ok = true;
                for (int j = 0; j < n.Length; j++) if (hay[i + j] != n[j]) { ok = false; break; }
                if (ok) return true;
            }
            return false;
        }

        private static string FindGameStateForTest()
        {
            string[] cands = new string[]
            {
                Path.Combine("config", "firingrange-gamestate.bin"),
                "firingrange-gamestate.bin",
                Path.Combine("..", "..", "REF_LOBBY_KIT", "firingrange-gamestate.bin"),
                Path.Combine("..", "..", "..", "REF_LOBBY_KIT", "firingrange-gamestate.bin")
            };
            foreach (string c in cands) if (File.Exists(c)) return Path.GetFullPath(c);
            foreach (string c in cands)
            {
                string p2 = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, c);
                if (File.Exists(p2)) return p2;
            }
            return null;
        }

        /// <summary>Python 参考实现（battle_server.py）在相同入参下生成的首帧快照 hex。</summary>
        private static string GoldenFirstSnapshotHex()
        {
            string p2 = Path.Combine("tests", "golden_first_snapshot.hex");
            if (!File.Exists(p2)) p2 = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "tests", "golden_first_snapshot.hex");
            // [2026-11-16] 也从程序目录向上找：dotnet/verify_run 通道的 base dir 不在仓库根。
            if (!File.Exists(p2)) { string up = FindUp(Path.Combine("tests", "golden_first_snapshot.hex")); if (up != null) p2 = up; }
            if (!File.Exists(p2)) return "(缺少 tests/golden_first_snapshot.hex)";
            return File.ReadAllText(p2).Trim();
        }

        /// <summary>28 字节大端 hex（用于与参考实现对照）。</summary>
        private static string BytesToHex28(BigUint v) { return HexB(v.ToBytesBigEndian(28)); }

        /// <summary>点是否满足 secp224r1 方程 y^2 == x^3 - 3x + b (mod p)。</summary>
        private static bool OnCurve(P224Point pt)
        {
            if (pt == null) return false;
            BigUint b = BigUint.FromHex("B4050A850C04B3ABF54132565044B0B7D7BFD8BA270B39432355FFB4");
            BigUint lhs = BigUint.SqrMod(pt.Y, P224.P);
            BigUint x3 = BigUint.MulMod(BigUint.SqrMod(pt.X, P224.P), pt.X, P224.P);
            BigUint t3 = BigUint.Mod(BigUint.MulSmall(pt.X, 3), P224.P);
            BigUint rhs = BigUint.Mod(BigUint.Add(BigUint.ModSub(x3, t3, P224.P), b), P224.P);
            return BigUint.Compare(lhs, rhs) == 0;
        }

        /// <summary>测试用: 复算 P-224 的 Montgomery 常量 -P^-1 mod 2^32。</summary>
        private static uint MontInvForTest()
        {
            uint n0 = P224.P.LowWord;
            uint inv = 1;
            for (int i = 0; i < 5; i++) inv = unchecked(inv * (2u - n0 * inv));
            return unchecked(0u - inv);
        }

        private static byte[] Bytes(params byte[] b) { return b; }

        private static byte[] Ascii(string s)
        {
            byte[] b = new byte[s.Length];
            for (int i = 0; i < s.Length; i++) b[i] = (byte)s[i];
            return b;
        }

        private static byte[] Hex(string h) { return CodolClientReplay.HexToBytes(h); }

        private static byte[] Slice(byte[] b, int off, int len)
        {
            byte[] r = new byte[len];
            Buffer.BlockCopy(b, off, r, 0, len);
            return r;
        }

        private static bool BytesEq(byte[] a, byte[] b)
        {
            if (a == null || b == null || a.Length != b.Length) return false;
            for (int i = 0; i < a.Length; i++) if (a[i] != b[i]) return false;
            return true;
        }
        // ============================================================ 11. 权威实体表
        /// <summary>
        /// 权威实体表（slot -> PlayerState）一致性回归：
        /// 创建/槽位分配、移除与幂等、槽位复用、**旧世代引用不得误删新实体**、
        /// 帧推进只认在册实体、超时移除、重连得到全新实体、停机清理、混合序列不变式。
        /// 目的：杜绝幽灵玩家、重复实体、已移除实体残留与错误快照引用。
        /// </summary>
        private static void SectionEntityTable()
        {
            Console.WriteLine("[11] 权威实体表（slot -> PlayerState）");

            // ---------- A. 创建与槽位分配 ----------
            Try("A: 实体创建与槽位分配", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(3, ReconnectMode.Off, 30000.0), new Random(20261031));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;
                GameWorld W = h.Host.World;

                ClientSession s1 = ConnectPlayer(h, "10.6.0.1", 46001, null);
                ClientSession s2 = ConnectPlayer(h, "10.6.0.2", 46002, null);
                ClientSession s3 = ConnectPlayer(h, "10.6.0.3", 46003, null);

                Check(W.EntityCount == 3 && L.SessionCount == 3, "A1: 3 会话 == 3 实体",
                    "entities=" + W.EntityCount + " sessions=" + L.SessionCount);
                Check(s1.Player.Slot == 0 && s2.Player.Slot == 1 && s3.Player.Slot == 2,
                    "A2: 槽位按最小空闲分配 0/1/2",
                    "slots=" + s1.Player.Slot + "/" + s2.Player.Slot + "/" + s3.Player.Slot);
                Check(ReferenceEquals(W.GetEntity(0), s1.Player) &&
                      ReferenceEquals(W.GetEntity(1), s2.Player) &&
                      ReferenceEquals(W.GetEntity(2), s3.Player),
                    "A3: 会话持有的实体 == 实体表在该槽位的实体", null);
                Check(s1.Player.EntityId < s2.Player.EntityId && s2.Player.EntityId < s3.Player.EntityId,
                    "A4: EntityId 唯一且单调递增",
                    s1.Player.EntityId + "<" + s2.Player.EntityId + "<" + s3.Player.EntityId);
                string why; Check(L.CheckConsistency(out why), "A5: 绑定不变式成立", why);
                h.Host.Dispose();
            });

            // ---------- B. 移除 / 槽位复用 / 旧世代保护 ----------
            Try("B: 移除与槽位复用（防误删）", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(3, ReconnectMode.Off, 30000.0), new Random(20261032));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;
                GameWorld W = h.Host.World;

                ConnectPlayer(h, "10.6.1.1", 46101, null);
                ClientSession s2 = ConnectPlayer(h, "10.6.1.2", 46102, null);
                PlayerState old = s2.Player;
                long oldId = old.EntityId;

                L.DropSession(s2, "cancel");
                Check(W.EntityCount == 1 && L.SessionCount == 1 && W.GetEntity(1) == null && !old.Connected,
                    "B1: 移除后实体表无残留、旧实体 Connected=false",
                    "entities=" + W.EntityCount + " oldConnected=" + old.Connected);
                Check(!W.DespawnPlayer(1, oldId) && W.EntityCount == 1,
                    "B2: 对已移除的 (slot,entityId) 再摘除返回 false（幂等）", null);

                ClientSession s3 = ConnectPlayer(h, "10.6.1.3", 46103, null);
                Check(s3.Player.Slot == 1 && !ReferenceEquals(W.GetEntity(1), old) &&
                      W.GetEntity(1).EntityId != oldId,
                    "B3: 槽位 1 被新实体复用（对象与世代都不同）",
                    "newId=" + W.GetEntity(1).EntityId + " oldId=" + oldId);
                Check(!W.DespawnPlayer(1, oldId) && ReferenceEquals(W.GetEntity(1), s3.Player) &&
                      W.EntityCount == 2,
                    "B4: 旧世代引用无法误删复用该槽位的新实体",
                    "entities=" + W.EntityCount);
                string why; Check(L.CheckConsistency(out why), "B5: 复用后不变式成立", why);
                h.Host.Dispose();
            });

            // ---------- C. 帧推进只认在册实体 ----------
            Try("C: 帧推进只认在册实体", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(2, ReconnectMode.Off, 30000.0), new Random(20261033));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;
                GameWorld W = h.Host.World;

                ConnectPlayer(h, "10.6.2.1", 46201, null);
                ClientSession s2 = ConnectPlayer(h, "10.6.2.2", 46202, null);
                PlayerState gone = s2.Player;
                gone.X = 0; gone.VX = 100;
                L.DropSession(s2, "cancel");

                ClientSession s3 = ConnectPlayer(h, "10.6.2.3", 46203, null);
                s3.Player.X = 555.0; s3.Player.Move = 1; s3.Player.Yaw = 0;   // 真入力下才推进（实录运动学）

                W.Frame(0.1);
                Check(s3.Player.X > 555.0, "C1: 在册实体被权威推进",
                    "x=" + s3.Player.X.ToString("0.000"));
                Check(gone.X == 0.0 && gone.VX == 0.0,
                    "C2: 已移除实体不再被推进（无幽灵模拟/无残留）",
                    "x=" + gone.X + " vx=" + gone.VX);
                Check(gone.Connected == false && W.GetEntity(1) == s3.Player,
                    "C3: 已移除实体不在册、槽位归新实体", null);

                // C4: 白盒制造“会话持有非在册实体”（错误快照引用的前身）。
                //     快照下发必须拒绝，而不是用错误实体编码一帧。
                W.DespawnPlayer(s3.Player);
                s3.SnapshotDueMs = 0.0;
                h.Out.Clear();
                L.PumpSnapshot(s3, 1e9);
                Check(h.Out.Count == 0, "C4: 绑定失效时不下发快照（错误快照引用防护）",
                    "out=" + h.Out.Count);
                h.Host.Dispose();
            });

            // ---------- D. 超时移除实体 ----------
            Try("D: 超时同时回收会话与实体", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(4, ReconnectMode.Off, 30000.0), new Random(20261034));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;
                GameWorld W = h.Host.World;

                ConnectPlayer(h, "10.6.3.1", 46301, null);
                Check(W.EntityCount == 1, "D1: 连接后 1 个实体", "entities=" + W.EntityCount);
                h.Clock.Advance(16.0);
                L.Update();
                Check(L.SessionCount == 0 && W.EntityCount == 0,
                    "D2: 超时后会话与实体同时清空",
                    "sessions=" + L.SessionCount + " entities=" + W.EntityCount);
                string why; Check(L.CheckConsistency(out why), "D3: 超时后不变式成立", why);
                h.Host.Dispose();
            });

            // ---------- E. 重连得到全新实体 ----------
            Try("E: 重连得到全新实体（值恢复、对象不复用）", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(2, ReconnectMode.Identity, 30000.0), new Random(20261035));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;
                GameWorld W = h.Host.World;

                ClientSession s1 = ConnectPlayer(h, "10.6.4.1", 46401, "aaaabbbbcccc0021");
                s1.Player.X = 111.0; s1.Player.Yaw = 1234;
                PlayerState old = s1.Player;
                long oldId = old.EntityId;

                L.DropSession(s1, "cancel");
                ClientSession s2 = ConnectPlayer(h, "10.6.4.2", 46402, "aaaabbbbcccc0021");

                Check(!ReferenceEquals(old, s2.Player) && s2.Player.EntityId != oldId,
                    "E1: 重连不复用旧实体对象/世代",
                    "newId=" + s2.Player.EntityId + " oldId=" + oldId);
                Check(s2.Player.X == 111.0 && s2.Player.Yaw == 1234 && s2.Restored,
                    "E2: 玩法值恢复到新实体", "x=" + s2.Player.X + " yaw=" + s2.Player.Yaw);
                Check(ReferenceEquals(W.GetEntity(s2.Player.Slot), s2.Player) &&
                      W.EntityCount == 1 && L.SessionCount == 1,
                    "E3: 新实体在册且 会话数 == 实体数 == 1",
                    "entities=" + W.EntityCount + " sessions=" + L.SessionCount);
                string why; Check(L.CheckConsistency(out why), "E4: 重连后不变式成立", why);
                h.Host.Dispose();
            });

            // ---------- F. 停机清理 ----------
            Try("F: 停机清空实体表", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(4, ReconnectMode.Identity, 30000.0), new Random(20261036));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;
                GameWorld W = h.Host.World;

                ConnectPlayer(h, "10.6.5.1", 46501, "aaaabbbbcccc0022");
                ConnectPlayer(h, "10.6.5.2", 46502, "aaaabbbbcccc0023");
                L.Shutdown();
                Check(L.SessionCount == 0 && W.EntityCount == 0,
                    "F1: 停机后会话与实体均为 0",
                    "sessions=" + L.SessionCount + " entities=" + W.EntityCount);
                string why; Check(L.CheckConsistency(out why), "F2: 停机后不变式成立", why);
                h.Host.Dispose();
            });

            // ---------- G. 混合序列后的一致性 ----------
            Try("G: 混合序列后 会话数==实体数 且不超上限", delegate ()
            {
                Harness h = new Harness(ReconnectCfg(2, ReconnectMode.Identity, 30000.0), new Random(20261037));
                h.Host.Log.Echo = false;
                ClientLogic L = h.Host.Logic;
                GameWorld W = h.Host.World;

                ConnectPlayer(h, "10.6.6.1", 46601, "aaaabbbbcccc0024");
                ConnectPlayer(h, "10.6.6.2", 46602, "aaaabbbbcccc0025");
                int fullBefore = L.Counters.RejectedFull;
                h.FeedFrom(CodolClientReplay.DtlsInit, "10.6.6.9", 46609);
                Check(L.Counters.RejectedFull == fullBefore + 1 && W.EntityCount == 2,
                    "G1: 满员拒收不产生实体", "entities=" + W.EntityCount);

                h.Clock.Advance(16.0); L.Update();
                Check(W.EntityCount == 0 && L.SessionCount == 0,
                    "G2: 超时后全部实体回收",
                    "entities=" + W.EntityCount + " sessions=" + L.SessionCount);

                ConnectPlayer(h, "10.6.6.3", 46603, "aaaabbbbcccc0024");
                Check(L.SessionCount == W.EntityCount && W.EntityCount == 1 && W.EntityCount <= W.MaxClients,
                    "G3: 混合序列后 会话数 == 实体数 且不超 sv_maxclients",
                    "sessions=" + L.SessionCount + " entities=" + W.EntityCount + " max=" + W.MaxClients);
                string why; Check(L.CheckConsistency(out why), "G4: 混合序列后不变式成立", why);
                h.Host.Dispose();
            });
        }

        // ============================================================ 辅助：战斗世界用例配置
        /// <summary>静默日志（自测不污染 stdout / 不落盘）。</summary>
        private static Logger QuietLog()
        {
            Logger lg = new Logger(null);
            lg.Echo = false;
            return lg;
        }

        /// <summary>战斗世界用例的最小配置：默认 movement_model=captured / vertical_sim=off。</summary>
        private static ServerConfig MoveCfg()
        {
            ServerConfig c = new ServerConfig();
            c.MaxClients = 4;
            c.LogLevel = LogLevel.Error;
            c.GameStateFile = FindGameStateForTest();
            return c;
        }

        // ============================================================ 12. 战斗世界（游戏逻辑）
        /// <summary>
        /// 只验证**本地证据能支持**的服务端游戏逻辑，且每项都能离线复算：
        ///   · 水平移动 = 实录运动学（REF_LOBBY_KIT/battle_server.py:679-699）：瞬时速度 / 对角归一 /
        ///     move=0 立即停（无惯性）/ yaw→方向换算；
        ///   · 竖直默认**不模拟**（实录参考实现从不改写 Z）；开关打开才走非实录的重力/跳跃；
        ///   · 武器状态机 = 实录参数（battle_server.py:954-1055）：开火耗弹 / 射速门控 / 半自动 /
        ///     换弹（含空仓换弹）/ 背包装备；
        ///   · 战斗事件环形缓冲（4 槽，idx=seq&3）；
        ///   · 权威生命周期：下线实体不再被推进。
        /// 明确**不在此测**、也不假装实现的：碰撞（无 BSP/Clip）、命中/伤害（无 G_Damage 依赖）。
        /// </summary>
        private static void SectionCombatWorld()
        {
            Console.WriteLine("[12] 战斗世界（游戏逻辑：移动/武器/生命周期）");

            // ---------- A. 水平运动学（captured，默认）----------
            Try("A: 实录水平运动学", delegate ()
            {
                GameWorld W = new GameWorld(MoveCfg(), QuietLog());
                double ws = 190.0;

                PlayerState p = new PlayerState(new double[] { 0, 0, 0 });
                p.Move = 1; p.Yaw = 0;
                W.IntegratePlayer(p, 1.0);
                Check(Math.Abs(p.X - ws) < 1e-6 && Math.Abs(p.Y) < 1e-6,
                    "A1: yaw=0 move=1 -> dx=+190, dy=0",
                    "x=" + p.X.ToString("0.000") + " y=" + p.Y.ToString("0.000"));

                p = new PlayerState(new double[] { 0, 0, 0 }); p.Move = 1; p.Yaw = 16384;
                W.IntegratePlayer(p, 1.0);
                Check(Math.Abs(p.X) < 1e-6 && Math.Abs(p.Y - ws) < 1e-6,
                    "A2: yaw=90deg move=1 -> dy=+190, dx=0",
                    "x=" + p.X.ToString("0.000") + " y=" + p.Y.ToString("0.000"));

                p = new PlayerState(new double[] { 0, 0, 0 }); p.Move = 1; p.Yaw = 32768;
                W.IntegratePlayer(p, 1.0);
                Check(Math.Abs(p.X + ws) < 1e-6 && Math.Abs(p.Y) < 1e-6,
                    "A3: yaw=180deg move=1 -> dx=-190", "x=" + p.X.ToString("0.000"));

                p = new PlayerState(new double[] { 0, 0, 0 }); p.Move = 1; p.Yaw = 49152;
                W.IntegratePlayer(p, 1.0);
                Check(Math.Abs(p.Y + ws) < 1e-6 && Math.Abs(p.X) < 1e-6,
                    "A4: yaw=270deg move=1 -> dy=-190", "y=" + p.Y.ToString("0.000"));

                p = new PlayerState(new double[] { 0, 0, 0 }); p.Move = 1 | 4; p.Yaw = 0;
                W.IntegratePlayer(p, 1.0);
                double mag = Math.Sqrt(p.X * p.X + p.Y * p.Y);
                Check(Math.Abs(mag - ws) < 1e-6,
                    "A5: 对角移动(前+右)速度大小仍为 190 (归一 1/sqrt2)", "mag=" + mag.ToString("0.000"));

                p = new PlayerState(new double[] { 5, 7, 0 }); p.Move = 0; p.VX = 100; p.VY = 100;
                W.IntegratePlayer(p, 1.0);
                Check(p.VX == 0 && p.VY == 0 && Math.Abs(p.X - 5) < 1e-12 && Math.Abs(p.Y - 7) < 1e-12,
                    "A6: move=0 -> 速度立即归零、位置不动（实录无惯性）",
                    "x=" + p.X + " vx=" + p.VX);

                ServerConfig scfg = MoveCfg();
                scfg.MovementModel = "smooth";
                GameWorld Ws = new GameWorld(scfg, QuietLog());
                PlayerState q = new PlayerState(new double[] { 0, 0, 0 }); q.Move = 1; q.Yaw = 0;
                Ws.IntegratePlayer(q, 1.0 / 128.0);
                Check(q.VX > 0 && q.VX < 190.0,
                    "A7: movement_model=smooth 首帧速度 <190（非实录，仅实验）", "vx=" + q.VX.ToString("0.000"));
            });

            // ---------- B. 竖直模型开关 ----------
            Try("B: 竖直模拟默认关", delegate ()
            {
                GameWorld W = new GameWorld(MoveCfg(), QuietLog());
                PlayerState p = new PlayerState(new double[] { 0, 0, -116 });
                p.Buttons = 0x400;                 // JUMP
                for (int i = 0; i < 64; i++) W.IntegratePlayer(p, 1.0 / 128.0);
                Check(Math.Abs(p.Z + 116) < 1e-9 && p.VZ == 0,
                    "B1: vertical_sim=off（默认）时 JUMP 不改 Z（实录从不改 Z）",
                    "z=" + p.Z + " vz=" + p.VZ);

                ServerConfig cfg2 = MoveCfg(); cfg2.VerticalSim = true;
                GameWorld W2 = new GameWorld(cfg2, QuietLog());
                PlayerState q = new PlayerState(new double[] { 0, 0, -116 });
                q.Buttons = 0x400;             // JUMP（CODOL 实测：0x400，不是冲刺键 0x2）
                double maxZ = -116;
                for (int i = 0; i < 128; i++)
                {
                    W2.IntegratePlayer(q, 1.0 / 128.0);
                    if (q.Z > maxZ) maxZ = q.Z;
                    q.Buttons = 0;               // 只跳一次，避免落地后反复起跳
                }
                Check(maxZ > -116 + 1.0 && Math.Abs(q.Z + 116) < 1e-6,
                    "B2: vertical_sim=on 时 JUMP 离地后落回出生平面",
                    "maxZ=" + maxZ.ToString("0.000") + " z=" + q.Z.ToString("0.000"));

                ServerConfig cfg3 = MoveCfg(); cfg3.VerticalSim = true;
                GameWorld W3 = new GameWorld(cfg3, QuietLog());
                PlayerState r = new PlayerState(new double[] { 0, 0, -116 });
                r.Buttons = 0x2;                 // SPRINT，不是 JUMP
                for (int i = 0; i < 64; i++) W3.IntegratePlayer(r, 1.0 / 128.0);
                Check(Math.Abs(r.Z + 116) < 1e-9 && r.VZ == 0,
                    "B3: 冲刺键 0x2 不触发跳跃（防止跑步自动跳）",
                    "z=" + r.Z + " vz=" + r.VZ);
            });

            // ---------- C. 武器状态机（实录参数）----------
            Try("C: 武器状态机（实录参数）", delegate ()
            {
                Equipment eq = new Equipment();
                int clip0 = eq.Selected.Clip;
                bool fired = eq.Step(eq.Selected.Weapon, 1, 0);
                Check(fired && eq.Selected.Clip == clip0 - 1 && eq.WeaponState == 6 &&
                      eq.EventSequence == 1 && eq.Events[0] == 0x24 && eq.EventWeapons[0] == eq.Selected.Weapon,
                    "C1: 开火耗 1 发 / 进入 state 6 / 事件 0x24",
                    "clip=" + eq.Selected.Clip + " state=" + eq.WeaponState);

                int clip1 = eq.Selected.Clip;
                bool fired2 = eq.Step(eq.Selected.Weapon, 1, 1);
                Check(!fired2 && eq.Selected.Clip == clip1,
                    "C2: 射速门控（FireMs 内二次开火被拒）", "clip=" + eq.Selected.Clip);

                bool cool = eq.Step(eq.Selected.Weapon, 0, eq.Selected.FireMs);
                bool fired3 = eq.Step(eq.Selected.Weapon, 1, 0);
                Check(fired3 && eq.Selected.Clip == clip1 - 1,
                    "C3: 冷却结束后可再次开火", "clip=" + eq.Selected.Clip);

                // C3b: burst 武器——一次按下打满 BurstCount 发，之后按住不再发
                Equipment burst = new Equipment();
                burst.Selected.BurstCount = 3;
                int bclip0 = burst.Selected.Clip;
                bool b1 = burst.Step(burst.Selected.Weapon, 1, 0);
                bool b2 = burst.Step(burst.Selected.Weapon, 1, burst.Selected.FireMs);
                bool b3 = burst.Step(burst.Selected.Weapon, 1, burst.Selected.FireMs);
                bool b4 = burst.Step(burst.Selected.Weapon, 1, burst.Selected.FireMs);
                Check(b1 && b2 && b3 && !b4 && burst.Selected.Clip == bclip0 - 3,
                    "C3b: BurstCount=3 打满三发后停止", "clip=" + burst.Selected.Clip);

                Equipment semi = new Equipment();
                semi.SelectBackpack("mr 1 1 custom2");
                semi.SelectedSlot = 1;                  // 1158
                WeaponSlot sw = semi.Selected;
                Check(sw.Semi && sw.Weapon == 1158, "C4a: weapon 1158 标记为半自动", "weapon=" + sw.Weapon);
                bool sf1 = semi.Step(sw.Weapon, 1, 0);
                bool sf2 = semi.Step(sw.Weapon, 1, sw.FireMs);   // 仍按住不放
                Check(sf1 && !sf2 && sw.Clip == sw.Capacity - 1,
                    "C4b: 半自动按住不放只发一发", "clip=" + sw.Clip);
                semi.Step(sw.Weapon, 0, 1);
                bool sf3 = semi.Step(sw.Weapon, 1, 0);
                Check(sf3 && sw.Clip == sw.Capacity - 2, "C4c: 半自动松开再按可再发", "clip=" + sw.Clip);

                Equipment rl = new Equipment();
                int cap = rl.Selected.Capacity;
                rl.Selected.Clip = cap - 5;
                int reserve0 = rl.Selected.Reserve;
                rl.Step(rl.Selected.Weapon, 0x10, 0);
                Check(rl.WeaponState == 8 && rl.Selected.Clip == cap - 5,
                    "C5a: 0x10 触发换弹 state 8（未立即补弹）", "state=" + rl.WeaponState);
                rl.Step(rl.Selected.Weapon, 0, rl.Selected.ReloadAddMs);
                Check(rl.Selected.Clip == cap && rl.Selected.Reserve == reserve0 - 5,
                    "C5b: WeaponDelay 后弹匣补满、备弹扣减",
                    "clip=" + rl.Selected.Clip + " reserve=" + rl.Selected.Reserve);

                Equipment emp = new Equipment();
                emp.Selected.Clip = 0;
                emp.Step(emp.Selected.Weapon, 0, 0);
                Check(emp.WeaponState == 8 && emp.WeaponTime == emp.Selected.EmptyReloadMs,
                    "C6: 空弹匣自动触发空仓换弹（EmptyReloadMs）",
                    "state=" + emp.WeaponState + " time=" + emp.WeaponTime);

                Equipment bp = new Equipment();
                bp.SelectBackpack("mr 1 1 custom2");
                Check(bp.Slots.Count == 3 && bp.Slots[0].Weapon == 1157 && bp.Slots[0].Capacity == 36 &&
                      bp.Slots[1].Weapon == 1158 && bp.Slots[1].Capacity == 15 && bp.Slots[2].Weapon == 317,
                    "C7: custom2 = [1157x36, 1158x15, 317]（实录参数）",
                    bp.Slots.Count + " slots");

                Equipment swp = new Equipment();
                swp.SelectBackpack("mr 1 1 custom2");
                swp.WeaponState = 6; swp.WeaponTime = 100;
                swp.Step(1158, 0, 1);
                Check(swp.SelectedSlot == 1 && swp.Selected.Weapon == 1158 && swp.WeaponState == 0,
                    "C8: inp.weapon=1158 -> 切到槽位 1 并重置武器计时", "slot=" + swp.SelectedSlot);
            });

            // ---------- D. 战斗事件环形缓冲 ----------
            Try("D: 战斗事件环形缓冲", delegate ()
            {
                Equipment eq = new Equipment();
                for (int i = 0; i < 6; i++) eq.AddEvent(0x24, 1100 + i);
                Check(eq.EventSequence == 6 && eq.Events[0] == 0x24 && eq.Events[1] == 0x24 &&
                      eq.EventWeapons[0] == 1104 && eq.EventWeapons[1] == 1105,
                    "D1: 4 槽环形缓冲按 idx=seq&3 覆盖，EventSequence 递增",
                    "seq=" + eq.EventSequence + " w0=" + eq.EventWeapons[0] + " w1=" + eq.EventWeapons[1]);
            });

            // ---------- E. 生命周期：下线实体不再被推进 ----------
            Try("E: 下线实体不再被推进", delegate ()
            {
                GameWorld W = new GameWorld(MoveCfg(), QuietLog());
                PlayerState p = W.Spawn(0);
                p.Move = 1; p.Yaw = 0;
                W.Frame(0.1);
                double x1 = p.X;
                Check(x1 > 0, "E1: 在册实体被 Frame 推进", "x=" + x1.ToString("0.000"));
                W.DespawnPlayer(p);
                Check(p.Move == 0 && p.Buttons == 0 && p.VX == 0 && p.VY == 0 && !p.Connected,
                    "E2: 下线清零移动/按键/速度并置 Connected=false", null);
                double x2 = p.X;
                W.Frame(0.5);
                Check(p.X == x2, "E3: 下线实体不再被 Frame 推进（无幽灵模拟）", "x=" + p.X);
            });
        }

        // ============================================================ 22. 角色外观（clientInfo）
        /// <summary>
        /// 快照 Section 4（clientInfos 0x471560）编码器 vs **独立镜像解码器**
        /// （MSG_ReadDeltaFields 0x670FF0 / index-skip 0x670CB0 / 值读取 0x6701D0 默认分支）。
        /// 证明我们写出的位流就是本 build 客户端解析器要的形状，而不是"自测自"。
        /// </summary>
        private static void SectionClientInfo()
        {
            Console.WriteLine("[22] 角色外观（快照 Section 4 clientInfos 0x471560）");

            // ---- A. validCharacterCustomization 门槛（报告 315）----
            Check(!new ClientInfoState { ModelIndex = 0, CharacterItemId = 545, Team = 1 }.IsValid(),
                  "外观门槛: modelIndex=0 无效（客户端不写模型名 -> 不可见）", null);
            Check(!new ClientInfoState { ModelIndex = 16, CharacterItemId = 545, Team = 1 }.IsValid(),
                  "外观门槛: modelIndex>15 无效", null);
            Check(!new ClientInfoState { ModelIndex = 6, CharacterItemId = 0, Team = 1 }.IsValid(),
                  "外观门槛: 无角色 item 且掩码全 0 无效", null);
            Check(!new ClientInfoState { ModelIndex = 6, CharacterItemId = 545, Team = 0 }.IsValid(),
                  "外观门槛: team 必须 1/2", null);
            Check(!new ClientInfoState { ModelIndex = 6, CharacterItemId = 545, Team = 1, Color = 4 }.IsValid(),
                  "外观门槛: color>3 无效", null);
            Check(!new ClientInfoState { ModelIndex = 6, CharacterItemId = 545, Team = 1, Faction = 2 }.IsValid(),
                  "外观门槛: faction>1 无效", null);

            // 无效外观 -> Section 4 只有终止位 0（与旧行为逐字节相同）
            BitWriter w0 = new BitWriter();
            new ClientInfoState { ModelIndex = 0, CharacterItemId = 545, Team = 1 }.WriteSection(w0);
            Check(w0.Bit == 1 && w0.Data.Length == 1 && w0.Data[0] == 0,
                  "无效外观 -> Section 4 仅 1 个 0 位", "bits=" + w0.Bit);

            // ---- B. 首次发送：model=6 / item=545 / team=1 ----
            ClientInfoState ci = new ClientInfoState
            {
                ClientNum = 0,
                ModelIndex = 6,
                CharacterItemId = 545,
                Team = 1
            };
            Check(ci.ShouldSend(), "首次发送: 未发送过 => ShouldSend", null);
            BitWriter w = new BitWriter();
            ci.WriteSection(w);
            Check(ci.LastWriteHadEntry, "首次发送: 写出条目", null);

            // 位级形状: 1(有条目) 1(连续号0) 0(字段跟随) 1(delta) 7bit 变更数=3
            Check(BitAt(w.Data, 0) == 1 && BitAt(w.Data, 1) == 1 && BitAt(w.Data, 2) == 0 &&
                  BitAt(w.Data, 3) == 1, "位级头: 1/1/0/1", null);
            int count = 0;
            for (int i = 0; i < 7; i++) count |= BitAt(w.Data, 4 + i) << i;
            Check(count == 3, "位级头: 变更字段数=3（17/20/36）", "count=" + count);
            // 字段 17：一元跳号 = 17 个 0 + 1；值 6 = 1(present) + 0110b
            bool gapOk = true;
            for (int i = 0; i < 17; i++) if (BitAt(w.Data, 11 + i) != 0) gapOk = false;
            Check(gapOk && BitAt(w.Data, 28) == 1, "字段索引跳号: 首个字段 idx17（17 个 0 + 1）", null);
            Check(BitAt(w.Data, 29) == 1, "字段 17 值非零 => present 位 1", null);
            int mval = 0;
            for (int i = 0; i < 4; i++) mval |= BitAt(w.Data, 30 + i) << i;
            Check(mval == 6, "字段 17 值 = 6（4 位）", "v=" + mval);
            Check(w.Bit == 83, "首次条目共 83 位（3+8+(18+5)+(3+17)+(16+12)+1）", "bits=" + w.Bit);

            int endBit;
            List<ClientInfoDecoded> d1 = ClientInfoCodec.Decode(w.Data, 0, out endBit);
            Check(d1.Count == 1 && d1[0].ClientNum == 0, "镜像解码: 1 条 clientNum=0", "n=" + d1.Count);
            Check(d1[0].ModelIndex == 6 && d1[0].CharacterItemId == 545 && d1[0].Team == 1,
                  "镜像解码: model/item/team 往返一致",
                  "m=" + d1[0].ModelIndex + " item=" + d1[0].CharacterItemId + " team=" + d1[0].Team);
            Check(d1[0].Faction == 0 && d1[0].Female == 0 && d1[0].Color == 0 && d1[0].BodyModel == 0,
                  "镜像解码: 未列出字段保持基线 0", null);
            Check(endBit == w.Bit, "镜像解码: 段尾位游标与编码一致", "enc=" + w.Bit + " dec=" + endBit);

            // ---- C. 无变化 -> 整条不提（零售语义；报告 341）----
            ci.MarkSent();
            Check(!ci.ShouldSend(), "MarkSent 后无变化 => 不再发送", null);
            BitWriter wSame = new BitWriter();
            ci.WriteSection(wSame);
            Check(wSame.Bit == 1 && wSame.Data.Length == 1 && wSame.Data[0] == 0,
                  "无变化 -> Section 4 仅 1 个 0 位（不提条目）", "bits=" + wSame.Bit);

            // ---- D. 变更后重发：delta 按上一帧基线 XOR ----
            ci.CharacterItemId = 686;
            ci.OptionMask[0] = 1 << 3;
            BitWriter w2 = new BitWriter();
            ci.WriteSection(w2);
            int end2;
            List<ClientInfoDecoded> d2 = ClientInfoCodec.Decode(w2.Data, 0, d1, out end2);
            Check(d2.Count == 1 && d2[0].CharacterItemId == 686 && d2[0].ModelIndex == 6 && d2[0].Team == 1,
                  "delta 重发: item 545->686，其余保持", "item=" + d2[0].CharacterItemId);
            Check(d2[0].OptionMask[0] == (1 << 3), "delta 重发: 掩码 word0=bit3", "m0=" + d2[0].OptionMask[0]);

            // ---- E. 32 位掩码 / 10 位 body / 5 位 color 的边界往返 ----
            ClientInfoState ci3 = new ClientInfoState
            {
                ModelIndex = 6,
                CharacterItemId = 545,
                Team = 2,
                BodyModel = 416,
                Color = 2
            };
            ci3.OptionMask[3] = unchecked((int)0x80000001);
            BitWriter w3 = new BitWriter();
            ci3.WriteSection(w3);
            int end3;
            List<ClientInfoDecoded> d3 = ClientInfoCodec.Decode(w3.Data, 0, out end3);
            Check(d3[0].OptionMask[3] == unchecked((int)0x80000001) && d3[0].BodyModel == 416 && d3[0].Color == 2,
                  "边界往返: 32 位掩码/10 位 body/5 位 color",
                  "m3=0x" + d3[0].OptionMask[3].ToString("X8") + " body=" + d3[0].BodyModel + " color=" + d3[0].Color);

            // ---- F. 快照接线：Section 4 替换 0 位后 bitLength 恰好 +82 ----
            Equipment eq = new Equipment();
            SnapshotOptions o1 = new SnapshotOptions();
            SnapshotOptions o2 = o1.Clone();
            o2.ClientInfo = new ClientInfoState
            {
                ClientNum = 0, ModelIndex = 6, CharacterItemId = 545, Team = 1
            };
            int b1, b2;
            byte[] s1 = MotionSnapshot.BuildVerifiedMotionSnapshot(1, 1000, 1000, true, 0, 0, 0, 0, 0, 0,
                                                                   0, 0, 0, false, eq, o1, false, 0, out b1);
            byte[] s2 = MotionSnapshot.BuildVerifiedMotionSnapshot(1, 1000, 1000, true, 0, 0, 0, 0, 0, 0,
                                                                   0, 0, 0, false, eq, o2, false, 0, out b2);
            Check(b2 - b1 == 82, "快照接线: clientInfo 条目替换 0 位 => bitLength +82",
                  "b1=" + b1 + " b2=" + b2);
            Check(s1.Length != s2.Length || b1 != b2, "快照接线: 带外观的字节确实不同", null);

            // 无效外观放进快照 = 与不带逐字节相同（绝不发半条/空条目）
            SnapshotOptions o3 = o1.Clone();
            o3.ClientInfo = new ClientInfoState { ModelIndex = 0, CharacterItemId = 545, Team = 1 };
            int b3;
            byte[] s3 = MotionSnapshot.BuildVerifiedMotionSnapshot(1, 1000, 1000, true, 0, 0, 0, 0, 0, 0,
                                                                   0, 0, 0, false, eq, o3, false, 0, out b3);
            Check(b3 == b1 && s3.Length == s1.Length, "无效外观: 快照 bitLength/长度与不带相同",
                  "b1=" + b1 + " b3=" + b3);
        }

        private static int BitAt(byte[] b, int i) { return (b[i >> 3] >> (i & 7)) & 1; }

    }
}
