// CODOL Combat Server v0.1 -- 游戏模式/队伍/计分/出生点
//
// 模式名来自 3.19 自己的 playlist 脚本（_byte_papers/playlist_plain.txt：gametype tdm/ffa/dom/sd/ctf/dmz/...）。
// 本文件只实现**服务端权威规则**；客户端的模式 UI/动画不在服务端范围。
//
// 当前实现（M0/M1）：
//   · FFA：个人击杀数到 ScoreLimit 或时间到（击杀最多者胜）
//   · TDM：两队击杀总分到 ScoreLimit 或时间到
//   · Coop/PvE：无限时间，先支持靶场/波次（M4 扩展）
//   · 队伍自动平衡、出生点选择（离敌人最远）、出生保护
// 未实现：目标模式（DOM/SD/CTF）在 M3 加入；此处预留 Objective 接口。
using System;
using System.Collections.Generic;

namespace Codol.Combat.Engine
{
    public enum GameModeKind
    {
        Ffa,
        Tdm,
        Coop,
        Domination,
        Sabotage,
        CaptureTheFlag,
        Unknown
    }

    public enum ObjectiveKind
    {
        CapturePoint,
        Flag,
        BombSite
    }

    public sealed class Objective
    {
        public string Name = "";
        public ObjectiveKind Kind;
        public double X, Y, Z;          // 当前位置
        public double HomeX, HomeY, HomeZ;
        public double Radius = 96.0;
        public int Owner = -1;          // CapturePoint/Flag 的所属队
        public double Progress;         // 占领/下包/拆包进度 [0,1]
        public int CarriedBy = -1;      // Flag 携带者 slot
        public bool Planted;
        public double BombLeft;
    }

    public sealed class GameMode
    {
        public GameModeKind Kind = GameModeKind.Unknown;
        public string RawGameType = "";
        /// <summary>0 = 无队伍（FFA/Coop）；2 = 两队。</summary>
        public int TeamCount = 0;
        public int ScoreLimit = 30;          // 击杀/目标分
        public double TimeLimitSec = 600.0;
        public int RoundLimit = 1;
        public bool FriendlyFire = false;
        public int SpawnProtectionMs = 2000;

        public bool Started = true;
        public bool Ended = false;
        public int WinningTeam = -1;
        public int WinningSlot = -1;
        public double TimeLeftSec;
        public readonly int[] TeamScores = new int[8];

        public readonly List<double[]> SpawnPoints = new List<double[]>();
        public readonly List<Objective> Objectives = new List<Objective>();
        public double ObjectiveRadius = 96.0;
        public double PlantTimeSec = 3.0;
        public double DefuseTimeSec = 5.0;
        public double BombTimerSec = 30.0;
        private readonly double[] _domScoreAcc = new double[8];
        // PVE 波次
        public int Wave;
        public int MaxWaves = 5;
        public int BotsPerWave = 4;
        public int BotHealth = 100;
        public double WaveDelaySec = 3.0;
        public double WaveTimer;
        public bool WaveActive;

        public static GameModeKind Parse(string gametype)
        {
            string g = (gametype ?? "").Trim().ToLowerInvariant();
            switch (g)
            {
                case "ffa":
                case "dm":
                case "gun":
                case "oic":
                    return GameModeKind.Ffa;
                case "tdm":
                case "combat":
                case "war":
                case "cha":
                case "clash":
                case "kc":
                case "tag":
                case "td":
                    return GameModeKind.Tdm;
                case "coop":
                case "firing":
                case "dmz":
                case "tdmz":
                case "zm":
                case "zsurv":
                case "zarena":
                case "zchamp":
                case "zhunt":
                    return GameModeKind.Coop;
                case "dom":
                case "hq":
                case "hp":
                    return GameModeKind.Domination;
                case "sd":
                case "sab":
                case "sr":
                case "des":
                    return GameModeKind.Sabotage;
                case "ctf":
                    return GameModeKind.CaptureTheFlag;
                default:
                    return GameModeKind.Unknown;
            }
        }

        public static GameMode Create(ServerConfig cfg)
        {
            GameMode m = new GameMode();
            m.RawGameType = cfg.GameType ?? "";
            m.Kind = Parse(cfg.GameType);
            m.FriendlyFire = cfg.FriendlyFire;
            m.SpawnProtectionMs = cfg.SpawnProtectionMs;
            if (cfg.ModeScoreLimit > 0) m.ScoreLimit = cfg.ModeScoreLimit;
            if (cfg.ModeTimeLimitSec > 0) m.TimeLimitSec = cfg.ModeTimeLimitSec;
            if (cfg.ModeRoundLimit > 0) m.RoundLimit = cfg.ModeRoundLimit;
            switch (m.Kind)
            {
                case GameModeKind.Ffa:
                    m.TeamCount = 0;
                    if (cfg.ModeScoreLimit <= 0) m.ScoreLimit = 30;
                    break;
                case GameModeKind.Tdm:
                    m.TeamCount = 2;
                    if (cfg.ModeScoreLimit <= 0) m.ScoreLimit = 75;
                    break;
                case GameModeKind.Coop:
                    m.TeamCount = 1;          // PvE 全体玩家同队；bot 用 team=1（不在 TeamCount 内）
                    m.TimeLimitSec = cfg.ModeTimeLimitSec > 0 ? cfg.ModeTimeLimitSec : 0.0;
                    m.ScoreLimit = cfg.ModeScoreLimit > 0 ? cfg.ModeScoreLimit : 0;
                    m.MaxWaves = cfg.PveWaves;
                    m.BotsPerWave = cfg.PveBotsPerWave;
                    m.BotHealth = cfg.PveBotHealth;
                    m.WaveDelaySec = cfg.PveWaveDelaySec;
                    m.WaveTimer = cfg.PveWaveDelaySec;
                    break;
                case GameModeKind.Domination:
                case GameModeKind.Sabotage:
                case GameModeKind.CaptureTheFlag:
                    m.TeamCount = 2;
                    break;
                default:
                    m.TeamCount = cfg.TeamCount > 0 ? cfg.TeamCount : 2;
                    break;
            }
            m.TimeLeftSec = m.TimeLimitSec;
            if (cfg.SpawnPoints.Count > 0)
                m.SpawnPoints.AddRange(cfg.SpawnPoints);
            else
                m.SpawnPoints.Add((double[])cfg.Spawn.Clone());
            m.ObjectiveRadius = cfg.ObjectiveRadius;
            m.PlantTimeSec = cfg.PlantTimeSec;
            m.DefuseTimeSec = cfg.DefuseTimeSec;
            m.BombTimerSec = cfg.BombTimerSec;
            m.BuildObjectives(cfg);
            return m;
        }

        private void BuildObjectives(ServerConfig cfg)
        {
            Objectives.Clear();
            double[] basePt = SpawnPoints[0];
            double[] second = SpawnPoints.Count > 1 ? SpawnPoints[1] : basePt;
            switch (Kind)
            {
                case GameModeKind.Domination:
                    {
                        string[] names = { "A", "B", "C" };
                        int n = Math.Max(1, Math.Min(3, cfg.ObjectivePoints.Count > 0 ? cfg.ObjectivePoints.Count : 3));
                        for (int i = 0; i < n; i++)
                        {
                            double[] p = cfg.ObjectivePoints.Count > i ? cfg.ObjectivePoints[i]
                                       : new double[] { basePt[0] + (i - 1) * 400, basePt[1], basePt[2] };
                            Objectives.Add(new Objective { Name = names[i], Kind = ObjectiveKind.CapturePoint,
                                X = p[0], Y = p[1], Z = p[2], HomeX = p[0], HomeY = p[1], HomeZ = p[2],
                                Radius = ObjectiveRadius, Owner = -1 });
                        }
                        break;
                    }
                case GameModeKind.CaptureTheFlag:
                    {
                        for (int t = 0; t < 2; t++)
                        {
                            double[] p = cfg.ObjectivePoints.Count > t ? cfg.ObjectivePoints[t] : (t == 0 ? basePt : second);
                            Objectives.Add(new Objective { Name = (t == 0 ? "蓝旗" : "红旗"), Kind = ObjectiveKind.Flag,
                                X = p[0], Y = p[1], Z = p[2], HomeX = p[0], HomeY = p[1], HomeZ = p[2],
                                Radius = ObjectiveRadius, Owner = t, CarriedBy = -1 });
                        }
                        break;
                    }
                case GameModeKind.Sabotage:
                    {
                        double[] p = cfg.ObjectivePoints.Count > 0 ? cfg.ObjectivePoints[0]
                                   : new double[] { basePt[0] + 400, basePt[1], basePt[2] };
                        Objectives.Add(new Objective { Name = "炸弹点", Kind = ObjectiveKind.BombSite,
                            X = p[0], Y = p[1], Z = p[2], HomeX = p[0], HomeY = p[1], HomeZ = p[2],
                            Radius = ObjectiveRadius });
                        if (ScoreLimit <= 0) ScoreLimit = 4;   // 默认 4 回合
                        break;
                    }
            }
        }

        public int NextTeam(GameWorld world)
        {
            if (TeamCount <= 0) return -1;
            int[] counts = new int[TeamCount];
            foreach (PlayerState p in world.Entities)
            {
                if (p == null || p.Team < 0 || p.Team >= TeamCount) continue;
                counts[p.Team]++;
            }
            int best = 0;
            for (int i = 1; i < TeamCount; i++)
                if (counts[i] < counts[best]) best = i;
            return best;
        }

        /// <summary>
        /// [MAP-DYNAMIC 2026-11-18] 换图时用**地图自身算出**的出生点替换模式里那份
        /// （原本是 cfg 的靶场坐标）。不替换的话 SelectSpawn 永远返回旧图坐标，
        /// 表现为"动态出生点算对了但玩家仍在旧位置/地板下"。
        /// </summary>
        public void SetSpawnPoint(double[] p)
        {
            if (p == null) return;
            SpawnPoints.Clear();
            SpawnPoints.Add((double[])p.Clone());
        }

        /// <summary>从配置的出生点里选一个离最近的活敌人最远的点；没有敌人时轮转。</summary>
        public double[] SelectSpawn(GameWorld world, PlayerState p, ref int cursor)
        {
            if (SpawnPoints.Count == 0) return null;
            if (SpawnPoints.Count == 1) return SpawnPoints[0];

            double[] best = null;
            double bestScore = double.MinValue;
            int start = cursor;
            for (int k = 0; k < SpawnPoints.Count; k++)
            {
                int i = (start + k) % SpawnPoints.Count;
                double[] s = SpawnPoints[i];
                double nearest = double.MaxValue;
                foreach (PlayerState other in world.Entities)
                {
                    if (other == null || ReferenceEquals(other, p) || other.IsDead || !other.Connected) continue;
                    if (p.Team >= 0 && other.Team == p.Team) continue;
                    double dx = other.X - s[0], dy = other.Y - s[1], dz = other.Z - s[2];
                    double d = dx * dx + dy * dy + dz * dz;
                    if (d < nearest) nearest = d;
                }
                if (nearest == double.MaxValue) nearest = 1e18;
                if (nearest > bestScore)
                {
                    bestScore = nearest;
                    best = s;
                }
            }
            if (best != null) cursor = (Array.IndexOf(SpawnPoints.ToArray(), best) + 1) % SpawnPoints.Count;
            return best;
        }

        public void OnKill(GameWorld world, PlayerState killer, PlayerState victim)
        {
            if (killer == null || victim == null) return;
            if (killer.Team >= 0 && killer.Team < TeamScores.Length) TeamScores[killer.Team] += 1;
            CheckScoreEnd(world);
        }

        public void Tick(GameWorld world, double dt)
        {
            if (Ended || !Started) return;
            if (TimeLimitSec > 0)
            {
                TimeLeftSec -= dt;
                if (TimeLeftSec <= 0.0)
                {
                    TimeLeftSec = 0.0;
                    EndByTime(world);
                    return;
                }
            }
            switch (Kind)
            {
                case GameModeKind.Domination: TickDomination(world, dt); break;
                case GameModeKind.CaptureTheFlag: TickCtf(world, dt); break;
                case GameModeKind.Sabotage: TickSabotage(world, dt); break;
                case GameModeKind.Coop: TickCoop(world, dt); break;
            }
        }

        /// <summary>PvE 波次骨架：清空一波 -> 等 delay -> 下一波；全部波次清空则胜利。</summary>
        private void TickCoop(GameWorld world, double dt)
        {
            if (MaxWaves <= 0) return;
            if (!WaveActive)
            {
                if (world.BotCount > 0) return;
                WaveTimer -= dt;
                if (WaveTimer > 0) return;
                if (Wave >= MaxWaves)
                {
                    Ended = true;
                    WinningTeam = 0;
                    world.LogModeEvent("PvE: 全部 " + MaxWaves + " 波已清空，玩家获胜");
                    return;
                }
                Wave++;
                WaveActive = true;
                world.CleanupDeadBots();
                for (int i = 0; i < BotsPerWave; i++)
                {
                    double[] pos = SpawnPoints.Count > 0 ? SpawnPoints[i % SpawnPoints.Count] : new double[] { 0, 0, 0 };
                    PlayerState bot = world.SpawnBot(pos, 1, BotHealth);
                    bot.Yaw = 0;
                }
                world.LogModeEvent("PvE: 第 " + Wave + "/" + MaxWaves + " 波 - " + BotsPerWave + " 个敌人");
            }
            else if (world.BotCount == 0)
            {
                WaveActive = false;
                WaveTimer = WaveDelaySec;
                world.LogModeEvent("PvE: 第 " + Wave + " 波已清空");
            }
        }

        private static bool InRadius(PlayerState p, Objective o)
        {
            double dx = p.X - o.X, dy = p.Y - o.Y, dz = p.Z - o.Z;
            return dx * dx + dy * dy + dz * dz <= o.Radius * o.Radius;
        }

        private void TickDomination(GameWorld world, double dt)
        {
            for (int i = 0; i < Objectives.Count; i++)
            {
                Objective o = Objectives[i];
                int t0 = 0, t1 = 0;
                foreach (PlayerState p in world.Entities)
                {
                    if (p == null || p.IsDead || !p.Connected || !InRadius(p, o)) continue;
                    if (p.Team == 0) t0++;
                    else if (p.Team == 1) t1++;
                }
                if (t0 > 0 && t1 == 0)
                {
                    if (o.Owner != 0)
                    {
                        o.Progress += dt / 2.0;         // 2 秒占领
                        if (o.Progress >= 1.0) { o.Progress = 0; o.Owner = 0; world.LogModeEvent("点 " + o.Name + " 被队 0 占领"); }
                    }
                }
                else if (t1 > 0 && t0 == 0)
                {
                    if (o.Owner != 1)
                    {
                        o.Progress += dt / 2.0;
                        if (o.Progress >= 1.0) { o.Progress = 0; o.Owner = 1; world.LogModeEvent("点 " + o.Name + " 被队 1 占领"); }
                    }
                }
                else if (t0 == 0 && t1 == 0)
                {
                    if (o.Progress > 0) { o.Progress -= dt / 2.0; if (o.Progress < 0) o.Progress = 0; }
                }

                if (o.Owner >= 0)
                {
                    int t = o.Owner;
                    _domScoreAcc[t] += dt;
                    while (_domScoreAcc[t] >= 1.0)
                    {
                        _domScoreAcc[t] -= 1.0;
                        TeamScores[t]++;
                        if (ScoreLimit > 0 && TeamScores[t] >= ScoreLimit)
                        {
                            Ended = true; WinningTeam = t;
                            world.LogModeEvent("队 " + t + " 占领分达到上限 " + ScoreLimit);
                            return;
                        }
                    }
                }
            }
        }

        private void TickCtf(GameWorld world, double dt)
        {
            for (int i = 0; i < Objectives.Count; i++)
            {
                Objective flag = Objectives[i];
                if (flag.CarriedBy >= 0)
                {
                    PlayerState carrier = world.GetEntity(flag.CarriedBy);
                    if (carrier == null || carrier.IsDead || !carrier.Connected)
                    {
                        flag.CarriedBy = -1;
                        flag.X = flag.HomeX; flag.Y = flag.HomeY; flag.Z = flag.HomeZ;   // 简化：直接回位
                        continue;
                    }
                    flag.X = carrier.X; flag.Y = carrier.Y; flag.Z = carrier.Z;
                    // 携带到己方旗点 -> 得分
                    for (int k = 0; k < Objectives.Count; k++)
                    {
                        Objective home = Objectives[k];
                        if (home.Owner != carrier.Team) continue;
                        if (InRadius(carrier, home))
                        {
                            TeamScores[carrier.Team]++;
                            world.LogModeEvent("队 " + carrier.Team + " 夺旗得分");
                            flag.CarriedBy = -1;
                            flag.X = flag.HomeX; flag.Y = flag.HomeY; flag.Z = flag.HomeZ;
                            if (ScoreLimit > 0 && TeamScores[carrier.Team] >= ScoreLimit)
                            {
                                Ended = true; WinningTeam = carrier.Team;
                            }
                            return;
                        }
                    }
                }
                else
                {
                    foreach (PlayerState p in world.Entities)
                    {
                        if (p == null || p.IsDead || !p.Connected) continue;
                        if (p.Team == flag.Owner) continue;   // 本方不能拿自家旗
                        if (InRadius(p, flag))
                        {
                            flag.CarriedBy = p.Slot;
                            world.LogModeEvent("slot=" + p.Slot + " 拿起" + flag.Name);
                            break;
                        }
                    }
                }
            }
        }

        private void TickSabotage(GameWorld world, double dt)
        {
            if (Objectives.Count == 0) return;
            Objective site = Objectives[0];
            if (!site.Planted)
            {
                foreach (PlayerState p in world.Entities)
                {
                    if (p == null || p.IsDead || !p.Connected || p.Team != 0) continue;
                    if (!InRadius(p, site)) { site.Progress = 0; continue; }
                    if ((p.Buttons & 0x2) != 0)
                    {
                        site.Progress += dt / Math.Max(0.1, PlantTimeSec);
                        if (site.Progress >= 1.0)
                        {
                            site.Planted = true;
                            site.BombLeft = BombTimerSec;
                            site.Progress = 0;
                            world.LogModeEvent("炸弹已安放，倒计时 " + BombTimerSec + "s");
                        }
                    }
                    break;
                }
                return;
            }

            site.BombLeft -= dt;
            if (site.BombLeft <= 0)
            {
                RoundWin(world, 0, "炸弹爆炸");
                return;
            }
            foreach (PlayerState p in world.Entities)
            {
                if (p == null || p.IsDead || !p.Connected || p.Team != 1) continue;
                if (!InRadius(p, site)) { site.Progress = 0; continue; }
                if ((p.Buttons & 0x2) != 0)
                {
                    site.Progress += dt / Math.Max(0.1, DefuseTimeSec);
                    if (site.Progress >= 1.0)
                    {
                        RoundWin(world, 1, "炸弹已拆除");
                        return;
                    }
                }
                break;
            }
        }

        private void RoundWin(GameWorld world, int team, string why)
        {
            TeamScores[team]++;
            world.LogModeEvent("队 " + team + " 赢下回合（" + why + "） 比分=" + TeamScores[0] + "/" + TeamScores[1]);
            ResetRound(world);
            if (ScoreLimit > 0 && TeamScores[team] >= ScoreLimit)
            {
                Ended = true;
                WinningTeam = team;
            }
        }

        public void ResetRound(GameWorld world)
        {
            foreach (Objective o in Objectives)
            {
                o.Planted = false;
                o.BombLeft = 0;
                o.Progress = 0;
                o.CarriedBy = -1;
                o.X = o.HomeX; o.Y = o.HomeY; o.Z = o.HomeZ;
                if (o.Kind == ObjectiveKind.CapturePoint) o.Owner = -1;
            }
            foreach (PlayerState p in world.Entities) world.RespawnPlayer(p);
        }

        private void CheckScoreEnd(GameWorld world)
        {
            if (Ended || ScoreLimit <= 0) return;
            if (TeamCount > 0)
            {
                for (int t = 0; t < TeamCount; t++)
                {
                    if (TeamScores[t] >= ScoreLimit)
                    {
                        Ended = true;
                        WinningTeam = t;
                        world.LogModeEvent("队伍 " + t + " 达到比分上限 " + ScoreLimit);
                        return;
                    }
                }
            }
            else
            {
                foreach (PlayerState p in world.Entities)
                {
                    if (p != null && p.Kills >= ScoreLimit)
                    {
                        Ended = true;
                        WinningTeam = -1;
                        WinningSlot = p.Slot;
                        world.LogModeEvent("玩家 slot=" + p.Slot + " 达到击杀上限 " + ScoreLimit);
                        return;
                    }
                }
            }
        }

        private void EndByTime(GameWorld world)
        {
            Ended = true;
            if (TeamCount > 0)
            {
                int best = 0;
                for (int t = 1; t < TeamCount; t++) if (TeamScores[t] > TeamScores[best]) best = t;
                bool tie = true;
                for (int t = 0; t < TeamCount; t++) if (TeamScores[t] != TeamScores[best]) tie = false;
                WinningTeam = tie ? -1 : best;
                world.LogModeEvent("时间结束，比分 " + string.Join("/", Array.ConvertAll(TeamScores, x => x.ToString())));
            }
            else
            {
                int bestSlot = -1, bestKills = -1;
                foreach (PlayerState p in world.Entities)
                {
                    if (p == null) continue;
                    if (p.Kills > bestKills) { bestKills = p.Kills; bestSlot = p.Slot; }
                }
                WinningSlot = bestSlot;
                world.LogModeEvent("时间结束，击杀最多 slot=" + bestSlot + " (" + bestKills + ")");
            }
        }

        public string Describe()
        {
            return Kind + " teams=" + TeamCount + " scoreLimit=" + ScoreLimit + " timeLimit=" + TimeLimitSec +
                   " spawns=" + SpawnPoints.Count;
        }
    }
}
