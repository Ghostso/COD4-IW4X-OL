// CODOL Combat Server v0.1 -- 自测分节：游戏逻辑（M0/M1）
//
// 覆盖：世界遮挡射击、命中部位/伤害、击杀计分、队伍/出生保护、模式胜负、出生点选择。
// 全部离线、确定性；不启动客户端。
using System;
using Codol.Combat.Codol;
using Codol.Combat.Engine;
using Codol.Combat.Net;

namespace Codol.Combat
{
    public static partial class SelfTest
    {
        /// <summary>永远在 10% 处命中的假世界（用于验证"墙挡枪"）。</summary>
        private sealed class WallWorld : IPmoveWorld
        {
            public bool Trace(PmVec start, PmVec end, PmVec mins, PmVec maxs, out PmTrace result)
            {
                result = new PmTrace();
                result.Fraction = 0.01f;   // 8192*0.01 ≈ 82，玩家在 500 ⇒ 被墙挡住
                result.Normal = new PmVec(-1f, 0f, 0f);
                result.EntityNum = 999;
                return true;
            }
        }

        private static ServerConfig GameCfg(string gametype, int maxClients)
        {
            ServerConfig c = new ServerConfig();
            c.MaxClients = maxClients;
            c.LogLevel = LogLevel.Error;
            c.GameType = gametype;
            c.Spawn = new double[] { 0, 0, 0 };
            c.SpawnProtectionMs = 0;
            c.FriendlyFire = false;
            c.SpawnPoints.Clear();
            return c;
        }

        private static int PitchForHeight(double eyeZ, double targetZ, double dist)
        {
            // dirZ = -sin(pitch)；换算成 16-bit 角度（360/65536）
            double dz = targetZ - eyeZ;
            double sin = -dz / dist;
            if (sin > 1) sin = 1;
            if (sin < -1) sin = -1;
            double rad = Math.Asin(sin);
            return (int)Math.Round(rad * 65536.0 / (2.0 * Math.PI));
        }

        internal static void SectionGameLogic()
        {
            // ---------- A. 世界遮挡 + 命中/伤害 ----------
            Try("GA: 射击的世界遮挡与命中部位", delegate ()
            {
                ServerConfig cfg = GameCfg("tdm", 4);
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState shooter = w.Spawn(0);
                PlayerState victim = w.Spawn(1);
                victim.SpawnProtectedUntilMs = 0;
                shooter.X = 0; shooter.Y = 0; shooter.Z = 0; shooter.Yaw = 0;
                victim.X = 500; victim.Y = 0; victim.Z = 0;

                GameWorld.ShotResult r;
                int bodyPitch = PitchForHeight(60, 30, 500);
                shooter.Pitch = bodyPitch;
                bool hit = w.ProcessShot(shooter, 30, 8192, out r);
                Check(hit && r.Hit && !r.Headshot && r.Damage == 30 && victim.Health == 70,
                    "GA1: 躯干命中：30 伤害、剩 70", "dmg=" + r.Damage + " hp=" + victim.Health);

                victim.Health = 100; victim.IsDead = false;
                shooter.Pitch = 0;                      // 眼高 60，落在头部带 55..72
                hit = w.ProcessShot(shooter, 30, 8192, out r);
                Check(hit && r.Headshot && r.Damage == 45 && victim.Health == 55,
                    "GA2: 头部命中 ×1.5", "dmg=" + r.Damage + " hp=" + victim.Health);

                // 墙：把碰撞世界换成 10% 命中的假墙（50 单位处），玩家在 500
                w.SetPmoveWorld(new WallWorld());
                victim.Health = 100;
                hit = w.ProcessShot(shooter, 30, 8192, out r);
                Check(!hit && r.WorldBlocked && victim.Health == 100,
                    "GA3: 墙挡住子弹（玩家不再受伤）", "blocked=" + r.WorldBlocked + " hp=" + victim.Health);

                // 同队不伤（队伍 0/1 已自动分配，强制同队）
                w.SetPmoveWorld(new GroundPlaneWorld(0f));
                victim.Team = shooter.Team;
                victim.Health = 100;
                hit = w.ProcessShot(shooter, 30, 8192, out r);
                Check(!hit && victim.Health == 100, "GA4: 友军不受伤（FriendlyFire=off）", null);
            });

            // ---------- B. 生命恢复（3.19 cfg） ----------
            Try("GB0: 生命恢复延迟与速率", delegate ()
            {
                ServerConfig cfg = GameCfg("tdm", 2);
                cfg.HealthRegenDelayMs = 1000;
                cfg.HealthRegenRate = 100.0;
                cfg.MaxHealth = 100;
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState p = w.Spawn(0);
                p.Health = 50;
                p.LastDamageMs = w.ServerTimeMs;
                for (int i = 0; i < 8; i++) w.Frame(0.25);   // ~2s，超过 1s 延迟
                Check(p.Health > 50 && p.Health <= 100,
                    "GB0a: 延迟后按 100/s 回血", "hp=" + p.Health);

                ServerConfig cfg2 = GameCfg("tdm", 2);
                cfg2.HealthRegenDelayMs = 60000;
                GameWorld w2 = new GameWorld(cfg2, QuietLog());
                PlayerState p2 = w2.Spawn(0);
                p2.Health = 50; p2.LastDamageMs = w2.ServerTimeMs;
                for (int i = 0; i < 8; i++) w2.Frame(0.25);
                Check(p2.Health == 50, "GB0b: 未过延迟不回血", "hp=" + p2.Health);
            });

            // ---------- B. 击杀/计分/模式胜负 ----------
            Try("GB: 击杀计分与 TDM 胜负", delegate ()
            {
                ServerConfig cfg = GameCfg("tdm", 4);
                cfg.ModeScoreLimit = 1;               // 1 杀即结束
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState a = w.Spawn(0);
                PlayerState b = w.Spawn(1);
                a.SpawnProtectedUntilMs = 0; b.SpawnProtectedUntilMs = 0;
                a.X = 0; a.Z = 0; a.Pitch = 0; a.Yaw = 0;
                b.X = 400; b.Y = 0; b.Z = 0;
                b.Health = 10; b.MaxHealth = 100;

                GameWorld.ShotResult r;
                bool lethal = w.ProcessShot(a, 100, 8192, out r);
                Check(lethal && b.IsDead && a.Kills == 1 && b.Deaths == 1,
                    "GB1: 击杀计数", "kills=" + a.Kills + " deaths=" + b.Deaths);
                Check(w.Mode != null && w.Mode.Ended && w.Mode.WinningTeam == a.Team,
                    "GB2: TDM 比分到上限 -> 模式结束、胜者为射手队",
                    "end=" + (w.Mode == null ? "?" : w.Mode.Ended.ToString()) +
                    " winner=" + (w.Mode == null ? -1 : w.Mode.WinningTeam));
            });

            Try("GC: FFA 胜负", delegate ()
            {
                ServerConfig cfg = GameCfg("ffa", 4);
                cfg.ModeScoreLimit = 1;
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState a = w.Spawn(0);
                PlayerState b = w.Spawn(1);
                Check(a.Team == -1 && b.Team == -1, "GC1: FFA 不分队", "a=" + a.Team + " b=" + b.Team);
                a.SpawnProtectedUntilMs = 0; b.SpawnProtectedUntilMs = 0;
                a.X = 0; a.Z = 0; a.Pitch = 0; a.Yaw = 0;
                b.X = 300; b.Y = 0; b.Z = 0; b.Health = 5;

                GameWorld.ShotResult r;
                w.ProcessShot(a, 50, 8192, out r);
                Check(w.Mode != null && w.Mode.Ended && w.Mode.WinningSlot == a.Slot,
                    "GC2: FFA 击杀上限 -> 该玩家获胜", "winner=" + (w.Mode == null ? -2 : w.Mode.WinningSlot));
            });

            // ---------- C. 出生点/出生保护/重生 ----------
            Try("GD: 出生点选择与出生保护", delegate ()
            {
                ServerConfig cfg = GameCfg("tdm", 4);
                cfg.SpawnPoints.Add(new double[] { -1000, 0, 0 });
                cfg.SpawnPoints.Add(new double[] { 1000, 0, 0 });
                cfg.SpawnProtectionMs = 2000;
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState a = w.Spawn(0);
                PlayerState b = w.Spawn(1);
                bool aOk = Math.Abs(a.X + 1000) < 1e-6 || Math.Abs(a.X - 1000) < 1e-6;
                bool bOk = Math.Abs(b.X + 1000) < 1e-6 || Math.Abs(b.X - 1000) < 1e-6;
                Check(aOk && bOk && a.X != b.X,
                    "GD1: 两个玩家被分到不同出生点", "ax=" + a.X + " bx=" + b.X);
                Check(a.SpawnProtectedUntilMs > 0,
                    "GD2: 出生保护已设置", "until=" + a.SpawnProtectedUntilMs);

                // 保护期内开枪无效
                a.SpawnProtectedUntilMs = 0;            // 攻击方不受保护
                b.X = 300; b.Y = 0; b.Z = 0; b.Health = 100;
                a.X = 0; a.Z = 0; a.Pitch = 0; a.Yaw = 0;
                GameWorld.ShotResult r;
                bool hit = w.ProcessShot(a, 30, 8192, out r);
                Check(!hit && b.Health == 100, "GD3: 出生保护吸收伤害", "hp=" + b.Health);

                // 打死 -> 3 秒后自动重生并再次获得保护
                b.SpawnProtectedUntilMs = 0;
                w.ProcessShot(a, 200, 8192, out r);
                Check(b.IsDead, "GD4: 击杀生效", null);
                for (int i = 0; i < 60; i++) w.Frame(0.07);   // Frame 的 dt 会被 MaxFrameTime 夹住，分帧推进
                Check(!b.IsDead && b.SpawnProtectedUntilMs > w.ServerTimeMs,
                    "GD5: 3 秒后自动重生且带出生保护",
                    "dead=" + b.IsDead + " until=" + b.SpawnProtectedUntilMs);
            });

            // ---------- D. 模式时间结束 ----------
            Try("GE: 时间结束判定", delegate ()
            {
                ServerConfig cfg = GameCfg("tdm", 4);
                cfg.ModeTimeLimitSec = 1.0;
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState a = w.Spawn(0);
                PlayerState b = w.Spawn(1);
                a.Team = 0; b.Team = 1;
                w.Mode.TeamScores[0] = 3;
                w.Mode.TeamScores[1] = 1;
                for (int i = 0; i < 30; i++) w.Frame(0.07);   // 2.1s > 1.0s
                Check(w.Mode.Ended && w.Mode.WinningTeam == 0,
                    "GE1: 时间到 -> 比分高者胜", "winner=" + (w.Mode == null ? -1 : w.Mode.WinningTeam));
            });

            // ---------- F. 武器定义表 / 弹丸 / 变形武器 ----------
            Try("GF: 武器定义表与变形", delegate ()
            {
                string json = "{"
                    + "\"weapons\":["
                    + "{\"id\":9000,\"name\":\"transform-a\",\"damage\":12,\"fire_ms\":200,\"capacity\":20,\"reserve\":60,"
                    + "\"alt_weapon\":9001,\"transform_ms\":300},"
                    + "{\"id\":9001,\"name\":\"transform-b\",\"damage\":40,\"fire_ms\":500,\"capacity\":5,\"reserve\":15,"
                    + "\"alt_weapon\":9000,\"pellets\":3,\"spread_deg\":0}"
                    + "],\"backpack1\":[9000],\"backpack2\":[9001]}";
                WeaponRegistry reg = WeaponRegistry.LoadFromText(json, "inline");
                // 本用例测的是「定义表 -> 建槽 / 变形」逻辑本身，
                // 用合成 id（9000/9001）验证，故放开客户端武器表上界；
                // 上界夹取另由 GF7 覆盖。
                reg.ClientTableLimit = 100000;
                reg.SanitizeBackpacks();
                Check(reg.Get(9000).Name == "transform-a" && reg.Get(9000).AltWeapon == 9001 &&
                      reg.Get(9001).Pellets == 3,
                    "GF1: 武器 JSON 解析（damage/alt/pellets）", null);

                Equipment eq = new Equipment(reg);
                Check(eq.Selected.Weapon == 9000 && eq.Selected.Damage == 12 &&
                      eq.Selected.Capacity == 20,
                    "GF2: Equipment 用定义表建槽", "w=" + eq.Selected.Weapon + " dmg=" + eq.Selected.Damage);

                eq.Step(9000, 0x10000, 0);
                Check(eq.Selected.Weapon == 9001 && eq.WeaponState == 16 &&
                      eq.Events[(eq.EventSequence - 2) & 3] == 0x23,
                    "GF3: 变形 -> alt 武器 + 事件 0x23/0x48",
                    "w=" + eq.Selected.Weapon + " state=" + eq.WeaponState + " seq=" + eq.EventSequence);
                eq.Step(9001, 0x10000, 0);   // 按住不放：不应重复变形
                Check(eq.Selected.Weapon == 9001, "GF4: 变形键按住不重复触发", "w=" + eq.Selected.Weapon);

                eq.Step(9001, 0, 0);                    // 松开
                eq.Step(9001, 0x10000, 0);              // 再按：B.alt=9000
                Check(eq.Selected.Weapon == 9000, "GF5: 再变形回原武器", "w=" + eq.Selected.Weapon);
                Check(eq.AltWeapon == 9001,
                    "GF6: ps+0x3E4 语义（AltWeapon=当前武器的替代形态，快照 idx53 用）",
                    "alt=" + eq.AltWeapon);
            });

            // ---------- GF7: 178 根因回归（武器索引越界 -> 视图实体槽空 -> cancelConnect） ----------
            Try("GF7: 客户端武器表上界夹取（178 回归）", delegate ()
            {
                // 客户端 0x00423AE0: mov eax,[0x827F738]; inc eax; cmp ecx,eax; jae ret
                // 索引 >= [0x827F738]+1 会被静默丢弃 -> 无 viewmodel 实体
                // -> 0x593E34 判视图实体槽为空 -> Com_Error("178 %d %s %s")
                // -> 0x77C290 发 cancelConnect 并清 clientState。
                // ⚠ 该上界随已加载 zone 变化（转储实测 1135，但那是断开后的状态），
                //   所以默认不夹取；这里模拟一次「表更短」的运行。
                WeaponRegistry r = new WeaponRegistry();
                Check(r.ClientTableLimit == int.MaxValue && r.IsClientIndexValid(1156),
                    "GF7a: 默认不夹取（上界随 zone 变化，不能写死）",
                    "limit=" + r.ClientTableLimit);

                r.ClientTableLimit = 1136;              // 模拟 [0x827F738]=1135 的运行
                r.Add(new WeaponDef { Id = 1156, Name = "over" });   // 越界
                r.Add(new WeaponDef { Id = 500, Name = "ok" });      // 表内
                Check(!r.IsClientIndexValid(1156) && r.IsClientIndexValid(500),
                    "GF7b: 收紧上界后 1156 越界 / 500 在表内",
                    "v1156=" + r.IsClientIndexValid(1156) + " v500=" + r.IsClientIndexValid(500));

                r.Backpack1.Add(1156);
                r.Backpack2.Add(1156); r.Backpack2.Add(1157); r.Backpack2.Add(1158);
                r.SanitizeBackpacks();
                bool allValid = r.IsClientIndexValid(r.Backpack1[0]);
                foreach (int id in r.Backpack2) allValid &= r.IsClientIndexValid(id);
                Check(allValid,
                    "GF7c: 夹取后所有背包武器索引均 < 1136（不再触发 178）",
                    "bp1=" + r.Backpack1[0] + " bp2=[" + string.Join(",", r.Backpack2.ConvertAll(x => x.ToString()).ToArray()) + "]");
            });

            // ---------- GF8: 真实武器表紧凑重编 ----------
            Try("GF8: 真实武器表重编成紧凑索引", delegate ()
            {
                // 真实表的 id 是 1000000+asset_index（121..8508），
                // 客户端表是紧凑索引，必须重编成 1..N 才能发进快照。
                string json = "{"
                    + "\"weapons\":["
                    + "{\"id\":1003702,\"asset_index\":3702,\"name\":\"m4_mp\",\"damage\":33,\"capacity\":30},"
                    + "{\"id\":1002493,\"asset_index\":2493,\"name\":\"ak47_mp\",\"damage\":45,\"capacity\":30},"
                    + "{\"id\":1003903,\"asset_index\":3903,\"name\":\"mp5k_mp\",\"damage\":40,\"capacity\":30}"
                    + "]}";
                WeaponRegistry reg = WeaponRegistry.LoadFromText(json, "inline");
                Check(reg.ById.Count == 3 && reg.Get(1003702).AssetIndex == 3702,
                    "GF8a: 原始 id 与 asset_index 都已解析", null);

                System.Collections.Generic.Dictionary<int, int> map =
                    reg.RenumberCompact(new string[] { "ak47_mp", "m4_mp", "mp5k_mp" });
                // 按 asset_index 升序：2493(ak47) -> 1, 3702(m4) -> 2, 3903(mp5k) -> 3
                Check(map[1002493] == 1 && map[1003702] == 2 && map[1003903] == 3,
                    "GF8b: 按 asset_index 升序重编 1..N",
                    "ak47=" + map[1002493] + " m4=" + map[1003702] + " mp5k=" + map[1003903]);
                Check(reg.ClientTableLimit == 4,
                    "GF8c: 重编后上界 = N+1", "limit=" + reg.ClientTableLimit);
                Check(reg.Backpack1.Count == 1 && reg.Get(reg.Backpack1[0]).Name == "ak47_mp",
                    "GF8d: 背包按名字优先选中 ak47_mp",
                    "bp1=" + (reg.Backpack1.Count > 0 ? reg.Get(reg.Backpack1[0]).Name : "-"));
                bool inRange = true;
                foreach (int id in reg.Backpack1) inRange &= reg.IsClientIndexValid(id);
                foreach (int id in reg.Backpack2) inRange &= reg.IsClientIndexValid(id);
                Check(inRange, "GF8e: 重编后背包索引全部在上界内", null);
            });

            Try("GG: 单发/多弹丸/距离衰减", delegate ()
            {
                ServerConfig cfg = GameCfg("tdm", 4);
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState shooter = w.Spawn(0);
                PlayerState victim = w.Spawn(1);
                victim.SpawnProtectedUntilMs = 0;
                shooter.X = 0; shooter.Z = 0; shooter.Yaw = 0;
                victim.X = 500; victim.Y = 0; victim.Z = 0;
                shooter.Pitch = PitchForHeight(60, 30, 500);

                WeaponDef single = new WeaponDef { Id = 1, Damage = 20, Range = 8192, Pellets = 1 };
                GameWorld.ShotResult r;
                w.ProcessShot(shooter, single, out r);
                Check(r.Hit && r.Damage == 20 && victim.Health == 80,
                    "GG1: 单发伤害来自定义", "dmg=" + r.Damage + " hp=" + victim.Health);

                victim.Health = 100;
                WeaponDef triple = new WeaponDef { Id = 2, Damage = 10, Range = 8192, Pellets = 3, SpreadDeg = 0 };
                w.ProcessShot(shooter, triple, out r);
                Check(r.Hit && r.Damage == 30 && victim.Health == 70,
                    "GG2: 3 弹丸命中同一目标累加", "dmg=" + r.Damage + " hp=" + victim.Health);

                victim.Health = 100;
                WeaponDef weak = new WeaponDef
                {
                    Id = 3, Damage = 100, Range = 8192, Pellets = 1,
                    FalloffStart = 100, FalloffEnd = 1000, FalloffMin = 0.5
                };
                w.ProcessShot(shooter, weak, out r);
                Check(r.Hit && r.Damage == 79,   // 命中面在 485 处: 1-((485-100)/900)*0.5 = 0.786 -> 79
                    "GG3: 距离衰减（命中面 485 处 ≈0.786 -> 79）", "dmg=" + r.Damage);
            });

            // ---------- GC. 6 锚点伤害曲线 + 部位倍率 ----------
            Try("GC: 伤害曲线", delegate ()
            {
                WeaponDef m9 = new WeaponDef { Id = 9, Damage = 50, Range = 8192 };
                m9.DamageEndpoints = new int[] { 50, 45, 45, 33, 24, 19 };
                m9.DamageRanges = new double[] { 275, 276, 700, 701, 900, 1200 };
                m9.DamageScales = new double[] { 1.0, 1.0 };
                m9.HitMultipliers = new double[18];
                for (int i = 0; i < 18; i++) m9.HitMultipliers[i] = 1.0;
                m9.HitMultipliers[2] = 1.4;

                Check(GameWorld.ComputeBulletDamage(m9, 275, 4, 0, 0, 0.5, 1.5) == 50,
                    "GC1: m9 @275 → 50", null);
                Check(GameWorld.ComputeBulletDamage(m9, 701, 4, 0, 0, 0.5, 1.5) == 33,
                    "GC2: m9 @701 → 33", null);
                Check(GameWorld.ComputeBulletDamage(m9, 900, 4, 0, 0, 0.5, 1.5) == 24,
                    "GC3: m9 @900 → 24", null);
                Check(GameWorld.ComputeBulletDamage(m9, 2000, 4, 0, 0, 0.5, 1.5) == 19,
                    "GC4: m9 超远 → 19", null);
                Check(GameWorld.ComputeBulletDamage(m9, 275, 2, 0, 0, 0.5, 1.5) == 70,
                    "GC5: m9 头部 ×1.4 → 70", null);

                WeaponDef aa = new WeaponDef { Id = 12, Damage = 25, Range = 8192 };
                aa.DamageEndpoints = new int[] { 25, 20, 15, 8, 0, 6 };
                aa.DamageRanges = new double[] { 115, 116, 230, 270, 0, 345 };
                aa.DamageScales = new double[] { 1.0, 1.0 };
                aa.HitMultipliers = new double[18];
                Check(GameWorld.ComputeBulletDamage(aa, 100, 4, 0, 0, 0.5, 1.5) == 25 &&
                      GameWorld.ComputeBulletDamage(aa, 345, 4, 0, 0, 0.5, 1.5) == 6,
                    "GC6: aa12 分段（100→25 / 345→6）", null);
            });

            // ---------- H. 目标模式（DOM / CTF / SD） ----------
            Try("GH: DOM 占点与计分", delegate ()
            {
                ServerConfig cfg = GameCfg("dom", 4);
                cfg.ObjectivePoints.Add(new double[] { 200, 0, 0 });
                cfg.ObjectiveRadius = 100;
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState a = w.Spawn(0);
                PlayerState b = w.Spawn(1);
                a.Team = 0; b.Team = 1;
                a.X = 200; a.Y = 0; a.Z = 0;
                b.X = -2000; b.Y = 0; b.Z = 0;   // 远离点

                for (int i = 0; i < 40; i++) w.Frame(0.07);   // 2.8s -> 占领
                Check(w.Mode.Objectives.Count == 1 && w.Mode.Objectives[0].Owner == 0,
                    "GH1: DOM 点被队 0 占领", "owner=" + (w.Mode.Objectives.Count > 0 ? w.Mode.Objectives[0].Owner : -9));
                for (int i = 0; i < 30; i++) w.Frame(0.07);   // 再 2.1s -> 至少 1 占领分
                Check(w.Mode.TeamScores[0] >= 1,
                    "GH2: 占领后按秒得分", "score=" + w.Mode.TeamScores[0]);
            });

            Try("GI: CTF 拿旗/交旗", delegate ()
            {
                ServerConfig cfg = GameCfg("ctf", 4);
                cfg.ObjectivePoints.Add(new double[] { -500, 0, 0 });   // 队0 家
                cfg.ObjectivePoints.Add(new double[] { 500, 0, 0 });    // 队1 家
                cfg.ObjectiveRadius = 80;
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState a = w.Spawn(0);
                PlayerState b = w.Spawn(1);
                a.Team = 0; b.Team = 1;
                a.X = 500; a.Y = 0; a.Z = 0;          // 站在敌方旗上
                b.X = -2000; b.Y = 0; b.Z = 0;
                w.Frame(0.07);
                Check(w.Mode.Objectives[1].CarriedBy == a.Slot,
                    "GI1: 拿起敌方旗", "carrier=" + w.Mode.Objectives[1].CarriedBy);

                a.X = -500;                            // 回到自家旗点
                w.Frame(0.07);
                Check(w.Mode.TeamScores[0] == 1 && w.Mode.Objectives[1].CarriedBy == -1,
                    "GI2: 交旗得分并复位", "score=" + w.Mode.TeamScores[0]);
            });

            Try("GJ: SD 下包/爆炸", delegate ()
            {
                ServerConfig cfg = GameCfg("sd", 4);
                cfg.ObjectivePoints.Add(new double[] { 200, 0, 0 });
                cfg.PlantTimeSec = 1.0;
                cfg.BombTimerSec = 1.0;
                cfg.ObjectiveRadius = 100;
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState a = w.Spawn(0);
                a.Team = 0;
                a.X = 200; a.Y = 0; a.Z = 0;
                a.Buttons = 0x2;                       // USE

                for (int i = 0; i < 20 && !w.Mode.Objectives[0].Planted; i++) w.Frame(0.07);
                Check(w.Mode.Objectives[0].Planted, "GJ1: 1 秒下包完成", null);
                for (int i = 0; i < 30 && !w.Mode.Ended && w.Mode.TeamScores[0] == 0; i++) w.Frame(0.07);
                Check(w.Mode.TeamScores[0] >= 1, "GJ2: 炸弹爆炸 -> 攻方赢回合", "score=" + w.Mode.TeamScores[0]);
            });

            // ---------- I. PVE：波次/Bot AI ----------
            Try("GK: PVE 波次生成与清空", delegate ()
            {
                ServerConfig cfg = GameCfg("coop", 4);
                cfg.PveWaves = 1;
                cfg.PveBotsPerWave = 2;
                cfg.PveBotHealth = 10;
                cfg.PveWaveDelaySec = 0.05;
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState a = w.Spawn(0);
                a.SpawnProtectedUntilMs = 0;

                for (int i = 0; i < 10; i++) w.Frame(0.07);
                Check(w.BotCount == 2 && w.Mode.Wave == 1,
                    "GK1: 第 1 波生成 2 个 bot", "bots=" + w.BotCount + " wave=" + w.Mode.Wave);

                // 把 bot 摆到正前方并秒杀
                int killed = 0;
                foreach (PlayerState bot in new System.Collections.Generic.List<PlayerState>(w.Entities))
                {
                    if (bot == null || !bot.IsBot) continue;
                    bot.X = 300 + killed * 50; bot.Y = 0; bot.Z = 0;
                    bot.Health = 1; bot.SpawnProtectedUntilMs = 0;
                    a.X = 0; a.Y = 0; a.Z = 0; a.Pitch = 0; a.Yaw = 0;
                    GameWorld.ShotResult r;
                    w.ProcessShot(a, new WeaponDef { Id = -1, Damage = 999, Range = 8192, Pellets = 1 }, out r);
                    killed++;
                }
                Check(w.BotCount == 0, "GK2: bot 被击杀", "killed=" + killed);

                for (int i = 0; i < 20; i++) w.Frame(0.07);
                Check(w.Mode.Ended && w.Mode.WinningTeam == 0,
                    "GK3: 全部波次清空 -> 玩家胜利", "end=" + w.Mode.Ended);
            });

            Try("GL: Bot 靠近并攻击玩家", delegate ()
            {
                ServerConfig cfg = GameCfg("coop", 4);
                cfg.PveWaves = 0;                 // 关掉自动波次，手工生成
                cfg.PveBotDamage = 7;
                cfg.PveBotRange = 2000;
                cfg.PveBotSpeed = 300;
                cfg.PveBotAttackMs = 200;
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState a = w.Spawn(0);
                a.SpawnProtectedUntilMs = 0;
                a.X = 0; a.Y = 0; a.Z = 0;

                PlayerState bot = w.SpawnBot(new double[] { 1000, 0, 0 }, 1, 100);
                double x0 = bot.X;
                for (int i = 0; i < 40; i++) w.Frame(0.07);
                Check(bot.X < x0 - 100, "GL1: bot 朝玩家移动", "x=" + bot.X + " from=" + x0);
                Check(a.Health < 100, "GL2: bot 在射程内开火", "hp=" + a.Health);
            });
        }
    }
}
