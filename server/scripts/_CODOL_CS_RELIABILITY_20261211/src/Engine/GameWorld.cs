// CODOL Combat Server v0.1 -- 地图 / 游戏模式 / 权威世界状态
//
// 分层参考 CoD4x_Server（SV_Map -> 地图与 gametype 初始化；SV_Frame -> 权威帧推进；
// sv_world/sv_snapshot -> 世界状态与快照），但**没有任何一行 CoD4x 代码被复制**。
//
// v0.1 的权威范围（必须如实标注）：
//   · 已实现 (默认与实录一致): 地图/游戏模式登记与校验、出生点、
//             yaw 方向下的水平运动积分 (瞬时速度、无惯性)、移动输入中继、每帧权威时间推进。
//   · 仅实验 (非实录常数, 默认关): 重力与跳跃的竖直积分 (vertical_sim=on)、
//             一阶近似加速 (movement_model=smooth)。
//   · 未实现: 地图 BSP/Clip 的真实碰撞与视线。参考实现的 client_movement 模式
//             同样是"服务端不模拟碰撞、由客户端预测 + 真实碰撞"。本版默认走
//             服务端积分，并提供同名的 client_movement 开关切换。
//   · 未实现: 弹道/伤害/命中判定（需要 CODOL 引擎的战斗实体表）。
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;
using Codol.Combat.Codol;
using Codol.Combat.Net;

namespace Codol.Combat.Engine
{
    public sealed class PlayerState
    {
        /// <summary>权威实体槽位（= GameWorld 实体表的键）。由 Spawn 赋值，运行期不得改写。</summary>
        public int Slot;
        /// <summary>实体世代号（单调递增）。用于区分"同一槽位的前后两个实体"，
        /// 使旧会话/旧引用无法误删复用该槽位的新实体。</summary>
        public long EntityId;

        public bool Connected;
        public double X, Y, Z;
        public double VX, VY, VZ;
        public int Pitch, Yaw, Roll;
        public int Move;                 // 位 1=前 2=后 4=右 8=左（与参考实现一致）
        public uint Buttons;
        public double AimFraction;
        /// <summary>[SERVER] 开火序号：给确定性散布用，不参与线格式。</summary>
        public int ShotCount;
        public bool Aiming;
        public uint LastCommandTime;
        public int InputsProcessed;
        public bool OnGround;

        // ---- 角色（loadout 同步；2026-12-12）----
        /// <summary>角色索引（客户端 loadout 记录 characterIndex，0..11）。</summary>
        public int CharacterIndex;
        /// <summary>角色物品 12 项（记录字 12..23）。</summary>
        public int[] CharacterItems = new int[12];

        // --- 权威战斗与伤害属性 ---
        public const int DefaultMaxHealth = 100;
        public int Health = DefaultMaxHealth;
        public int MaxHealth = DefaultMaxHealth;
        /// <summary>[3.19 cfg] 上次受伤的服务器毫秒；用于 scr_player_healthregentime。</summary>
        public long LastDamageMs;
        public double RegenAccumulator;
        public bool IsDead = false;
        public int Kills = 0;
        public int Deaths = 0;
        public int Assists = 0;
        public int Score = 0;
        // ---- 连杀/奖励（服务器权威，P4）：当前连杀 / 本局最高 / 已达成奖励档位(0=无) ----
        public int KillStreak = 0;
        public int BestKillStreak = 0;
        public int KillstreakAward = 0;
        /// <summary>队伍号（-1 = 未分队/自由模式；0/1 = 两队）。</summary>
        public int Team = -1;
        public double RespawnTimer = 0.0;
        /// <summary>出生保护截止的服务器毫秒时间（0 = 无保护）。</summary>
        public long SpawnProtectedUntilMs = 0;

        // ---- PvE（M4）：bot 实体 ----
        public bool IsBot;
        public int BotCooldownMs;
        public int BotDamage = 10;
        public double BotRange = 1500.0;
        public const double DefaultRespawnDelay = 3.0;

        /// <summary>
        /// 共享模拟层状态（movement_model=pmove 时使用；字段语义见 Pmove.cs 的偏移注释）。
        /// 默认模型（captured）不会读写它。
        /// </summary>
        public readonly PmoveState Pm = new PmoveState();

        public PlayerState(double[] spawn)
        {
            X = spawn[0]; Y = spawn[1]; Z = spawn[2];
            OnGround = true;
            Health = DefaultMaxHealth;
            MaxHealth = DefaultMaxHealth;
            IsDead = false;
            Pm.Origin = new PmVec((float)X, (float)Y, (float)Z);
            Pm.PmType = PmTypes.Player;
            Pm.GroundEntityNum = 0;
        }

        /// <summary>结算伤害，生命值归零时置阵亡并安排重生。</summary>
        public bool TakeDamage(int damage, PlayerState attacker)
        {
            if (IsDead || !Connected) return false;
            Health -= damage;
            if (Health <= 0)
            {
                Health = 0;
                IsDead = true;
                Deaths++;
                KillStreak = 0;                      // 阵亡：本人连杀清零
                KillstreakAward = 0;                 // 同步清零奖励档位（与 KillStreak 一致；BestKillStreak 保留）
                RespawnTimer = DefaultRespawnDelay;
                if (attacker != null && !ReferenceEquals(attacker, this))
                {
                    attacker.Kills++;
                    attacker.KillStreak++;           // 击杀者连杀+1
                    if (attacker.KillStreak > attacker.BestKillStreak)
                        attacker.BestKillStreak = attacker.KillStreak;
                }
                return true;
            }
            return false;
        }

        /// <summary>在指定出生点复活玩家，重置生命值与速度。</summary>
        public void Respawn(double[] spawn)
        {
            Health = MaxHealth;
            IsDead = false;
            RespawnTimer = 0.0;
            KillStreak = 0; KillstreakAward = 0;   // 重生(含回合开始直接重生)：当前连杀/奖励档清零；BestKillStreak 保留
            X = spawn[0]; Y = spawn[1]; Z = spawn[2];
            VX = 0; VY = 0; VZ = 0;
            Move = 0; Buttons = 0;
            OnGround = true;
            Pm.Origin = new PmVec((float)X, (float)Y, (float)Z);
            Pm.Velocity = PmVec.Zero;
            Pm.GroundEntityNum = 0;
            Pm.PmFlags = 0;
            Pm.PmType = PmTypes.Player;
        }

        /// <summary>玩家状态快照用明文坐标（x=右, y=前, z=上，与参考实现的字段顺序一致）。</summary>
        public void CopyTo(out double x, out double y, out double z, out double vx, out double vy)
        {
            x = X; y = Y; z = Z; vx = VX; vy = VY;
        }
    }

    public sealed class GameWorld
    {
        private readonly ServerConfig _cfg;
        private readonly Logger _log;

        public string MapName { get { return _mapName; } }
        private string _mapName;
        public string GameType { get { return _cfg.GameType; } }
        public int MaxClients { get { return _cfg.MaxClients; } }

        /// <summary>权威毫秒时钟（对应参考实现的 serverTime，从 1000 开始）。</summary>
        public long ServerTimeMs;
        public long TickCount;
        public int SnapshotsSent;
        public int GameStatesSent;
        public int PlayersRemoved;

        /// <summary>游戏状态（configstring）字节；来自配置里的 .bin 或内置最小表。</summary>
        public byte[] GameState;
        public string GameStateSource = "(none)";

        /// <summary>已登记的地图资产（仅登记，不解析 BSP）。</summary>
        public readonly List<string> RegisteredMaps = new List<string>();

        private readonly Dictionary<string, string> _maps = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);

        // ============================================================ 权威实体表（slot -> PlayerState）
        // 这是**唯一**的玩家实体权威来源：帧推进、快照、下线判定全部以此为准。
        // 历史上每帧从 _logic.Sessions 重建玩家列表，会因释放/槽位复用而与实体错配
        // （幽灵实体、重复实体、已移除实体残留）。现在会话只持有实体的引用，不再充当实体清单。
        private readonly Dictionary<int, PlayerState> _entities = new Dictionary<int, PlayerState>();
        private long _nextEntityId = 1;
        private int _nextBotSlot = 1000;

        // ---- 共享模拟层（movement_model=pmove 时才使用）----
        private readonly PmoveTuning _pmTune;
        private IPmoveWorld _pmWorld;

        // ---- 模式/队伍（M0/M1）----
        private GameMode _mode;
        private int _spawnCursor;
        /// <summary>
        /// [SPAWN-FIX 2026-11-18] 当前地图的出生点。
        /// 初始 = cfg.Spawn；TrySwitchMap 会按新图重算（见 ComputeSpawnForMap）。
        /// </summary>
        private double[] _spawn;
        public double[] CurrentSpawn { get { return _spawn ?? _cfg.Spawn; } }

        public GameMode Mode { get { return _mode; } }
        /// <summary>武器定义表（内置 + 可选 weapon_defs_file 覆盖）。</summary>
        public readonly WeaponRegistry Weapons;

        public GameWorld(ServerConfig cfg, Logger log)
        {
            _cfg = cfg;
            _log = log;
            _mapName = cfg.MapName;
            ServerTimeMs = 1000;

            _pmTune = new PmoveTuning();
            _pmTune.BaseSpeed = (int)Math.Round(cfg.WalkSpeed);
            _pmTune.Gravity = (int)Math.Round(cfg.Gravity);
            _pmTune.JumpVelocity = (float)cfg.JumpVelocity;
            // ADS 比例由武器/快照侧（Equipment + AimFraction）积分，Pmove 只消费。
            _pmTune.IntegrateAdsFraction = false;
            // [RE] 仅 dmz/tdmz gametype：buttons&2 → ×1.5，否则 ×0.5（默认关，见配置）。
            _pmTune.DmzMoveScales = cfg.PmoveDmzScales;

            // 碰撞世界：有文件就用它。两种 schema 自动识别：
            //   clipmap（planes/sides/brushes）→ 真实 brush 平面 + 精确 AABB fallback
            //   approx （ground_z/clips[]）   → 盒子集合
            string collisionPath = ResolvePath(cfg.CollisionFile);
            if (collisionPath != null)
            {
                string text = File.ReadAllText(collisionPath);
                if (text.IndexOf("\"brushes\"", StringComparison.Ordinal) >= 0)
                {
                    ClipmapPmoveWorld cm = ClipmapPmoveWorld.LoadFromText(text, cfg.CollisionFile);
                    cm.ContentsMask = cfg.CollisionContents;
                    // [SPAWN-FIX v2] ★ 首图也必须按 clipmap 的真实地板算出生点。
                    // 旧代码这里直接 `cm.GroundZ = cfg.Spawn[2]` 且 `_spawn` 从未设置，
                    // 于是开局出生 Z 恒为 cfg 的 -116 —— 在 killhouse 上就是悬在
                    // 地板(z=4)之上 120 单位、在 firingrange 上比地板(z=-130)高 14。
                    double[] firstSpawn = ComputeSpawnForMap(cm, cfg.Spawn);
                    cm.GroundZ = (float)firstSpawn[2];
                    cm.HasGround = true;
                    cm.EnsureTree();
                    _pmWorld = cm;
                    _spawn = firstSpawn;
                    if (log != null)
                        log.Info("PMOVE", "碰撞世界: " + cfg.CollisionFile + " (clipmap: 平面 brush "
                                 + cm.PlaneBrushCount + " / 盒子 brush " + cm.BoxBrushCount
                                 + ", 节点树 " + cm.TreeNodes + " 节点 / " + cm.TreeBrushes + " brush"
                                 + ", ground_z=" + cm.GroundZ.ToString("0.##")
                                 + ", contents=0x" + ((uint)cfg.CollisionContents).ToString("X8")
                                 + " 挡玩家 " + cm.BlockingBrushCount(cfg.CollisionContents) + "/" + cm.Brushes.Count + " brush)");
                    if (log != null)
                        log.Info("PMOVE", "首图出生点: " + firstSpawn[0].ToString("0.##") + "," +
                                 firstSpawn[1].ToString("0.##") + "," + firstSpawn[2].ToString("0.##"));
                }
                else
                {
                    BoxPmoveWorld bw = BoxPmoveWorld.LoadFromText(text, cfg.CollisionFile);
                    _pmWorld = bw;
                    if (log != null)
                        log.Info("PMOVE", "碰撞世界: " + cfg.CollisionFile + " (ground_z=" + bw.GroundZ.ToString("0.##")
                                 + ", boxes=" + bw.Boxes.Count + ")  ※ 近似碰撞");
                }
            }
            else
            {
                _pmWorld = new GroundPlaneWorld((float)cfg.Spawn[2]);
            }

            // 武器定义表：内置表 + 可选配置覆盖
            Weapons = WeaponRegistry.BuiltIn();
            string wdPath = ResolvePath(cfg.WeaponDefsFile);
            if (wdPath != null)
            {
                try
                {
                    Weapons = WeaponRegistry.Load(wdPath);
                    _log.Info("WEAPON", "武器定义表: " + cfg.WeaponDefsFile + " (" + Weapons.ById.Count + " 条)");
                    // [178 定案 2026-11-18] 真实表的 id 是 1000000+asset_index（121..8508），
                    // 而客户端武器表（0x1988B50）是按已装载 zone 压缩出的紧凑索引。
                    // 两者不同空间，必须重编成 1..N 才能发进快照。
                    if (cfg.WeaponRenumberCompact)
                    {
                        Dictionary<int, int> map = Weapons.RenumberCompact(cfg.WeaponBackpackNames);
                        _log.Info("WEAPON", "已重编紧凑索引 1.." + (Weapons.ClientTableLimit - 1) +
                                  "（原 id 空间 1000000+asset_index）");
                        // 打印背包实际选中的武器名，便于实机对照
                        var names = new List<string>();
                        foreach (int id in Weapons.Backpack1)
                        {
                            WeaponDef d = Weapons.Get(id);
                            names.Add(id + ":" + (d == null ? "?" : d.Name) +
                                      "(ai=" + (d == null ? 0 : d.AssetIndex) + ")");
                        }
                        foreach (int id in Weapons.Backpack2)
                        {
                            WeaponDef d = Weapons.Get(id);
                            names.Add(id + ":" + (d == null ? "?" : d.Name) +
                                      "(ai=" + (d == null ? 0 : d.AssetIndex) + ")");
                        }
                        _log.Info("WEAPON", "背包选中: " + string.Join(" | ", names.ToArray()));
                    }
                }
                catch (Exception ex)
                {
                    _log.Error("WEAPON", "weapon_defs_file 解析失败，继续用内置表: " + ex.Message);
                }
            }
            // cfg 显式背包（客户端武器表索引）。空 = 保持内置默认。
            Weapons.OverrideBackpacks(cfg.WeaponBackpack1, cfg.WeaponBackpack2);
            if (cfg.PlayerBackpack == 2) Weapons.DefaultBackpack = 2;
            else Weapons.DefaultBackpack = 1;

            // [178 定案 2026-11-18] 背包武器索引必须落在客户端武器表内，
            // 否则客户端静默丢弃该武器 -> 无 viewmodel 实体 -> 每帧
            // Com_Error("178 %d %s %s") -> 0x77C290 发 cancelConnect 并清 clientState。
            Weapons.SanitizeBackpacks();
            {
                var bp1 = new List<int>(Weapons.Backpack1);
                var bp2 = new List<int>(Weapons.Backpack2);
                _log.Info("WEAPON", "背包武器索引: bp1=[" + string.Join(",", bp1.ConvertAll(x => x.ToString()).ToArray()) +
                          "] bp2=[" + string.Join(",", bp2.ConvertAll(x => x.ToString()).ToArray()) +
                          "] 客户端表上界=" + Weapons.ClientTableLimit);
            }

            // 构造时就建模式，便于不经过 Initialize 的离线测试；Initialize 会按配置重建并打日志。
            _mode = GameMode.Create(_cfg);
            FriendlyFire = cfg.FriendlyFire;
        }

        /// <summary>测试/管理用：替换碰撞世界（进程内注入，不改配置）。</summary>
        public void SetPmoveWorld(IPmoveWorld world)
        {
            _pmWorld = world;
        }

        /// <summary>按房间地图动态切换世界（config/maps/&lt;map&gt;_clipmap.json 存在时）。</summary>
        public bool TrySwitchMap(string map, out string reason)
        {
            reason = null;
            if (string.IsNullOrEmpty(map)) return false;
            if (string.Equals(map, _mapName, StringComparison.OrdinalIgnoreCase)) return true;
            string rel = "config/maps/" + map + "_clipmap.json";
            string path = ResolvePath(rel);
            if (path == null) { reason = "缺 " + rel; return false; }
            try
            {
                string text = File.ReadAllText(path);
                ClipmapPmoveWorld cm = ClipmapPmoveWorld.LoadFromText(text, rel);
                cm.ContentsMask = _cfg.CollisionContents;
                // [SPAWN-FIX 2026-11-18] 换图后必须重算出生点。
                // 旧代码固定用 _cfg.Spawn[2]（firingrange 的 -116）当 ground_z，
                // 且玩家仍在 _cfg.Spawn 出生 —— 换到 mp_killhouse_sh 后
                // 服务端 541 帧都发同一个 pos=48,-572,-116，客户端表现为
                // "出生位置不对/卡在空中或墙里"。
                // [MAP-DYNAMIC] 换图后的出生点**只由这张图自己的几何决定**，
                // 不再从 cfg 的靶场坐标 (48,-572) 出发找。
                double[] newSpawn = ComputeSpawnDynamic(cm);
                cm.GroundZ = (float)newSpawn[2];
                cm.HasGround = true;
                cm.EnsureTree();
                _pmWorld = cm;
                _mapName = map;
                _spawn = newSpawn;
                // ★ 模式里那份出生点也必须换成新图的，否则 SelectSpawn 仍返回 cfg 的靶场坐标。
                if (_mode != null) _mode.SetSpawnPoint(newSpawn);
                // ★ [MAP-DYNAMIC] 换图后把**已经在线的玩家**一并搬到新图的出生点。
                //   实测故障：实体在换图前就按旧 cfg 坐标 (48,-572) 创建，换图只改了 _spawn，
                //   玩家仍停在旧坐标 ⇒ 客户端"等待玩家数据"时拿到的位置属于另一张图。
                int moved = 0;
                foreach (PlayerState p in new List<PlayerState>(_entities.Values))
                {
                    if (p == null || !p.Connected) continue;
                    RespawnPlayer(p);
                    moved++;
                }
                if (_log != null && moved > 0)
                    _log.Info("MAP", "换图后重放 " + moved + " 名玩家到新出生点");
                if (_log != null)
                {
                    _log.Info("MAP", "按房间地图切换世界: " + rel + " (brush " + cm.Brushes.Count +
                                     ", ground_z=" + cm.GroundZ.ToString("0.##") + ")");
                    _log.Info("MAP", "换图后出生点: " + newSpawn[0].ToString("0.##") + "," +
                                     newSpawn[1].ToString("0.##") + "," + newSpawn[2].ToString("0.##"));
                }
                return true;
            }
            catch (Exception e)
            {
                reason = e.Message;
                return false;
            }
        }

        /// <summary>
        /// [SPAWN-FIX 2026-11-18 v2] 按新地图算出生点。
        ///
        /// ⚠ 旧实现（v1）是「取全图**最低** brush 的底面 +1 +24」。实测它把玩家埋进地里：
        ///   · firingrange 在 cfg 点 (48,-572) 这一列，实心地板顶面是 **-130**，
        ///     而 v1 算出 minZ=-1504（世界底板）→ 出生 Z=-1479 ⇒ 地下 1349 单位；
        ///   · killhouse  同一列实心地板顶面是 **4**，v1 算出 -385（非实心 0x800 brush）→ 地下。
        ///
        /// 新实现（逐条对齐 3.19 的真实判据）：
        ///   1) **只认实心 brush**：`contents & ContentsMask == 0` 的一律跳过。
        ///      killhouse 那根 z[-385..-384] 的 brush 是 contents=0x800（非实心），
        ///      firingrange 的 z[-128..192] 是 0x8000000（非实心体积）—— 旧代码把它们也算了进去。
        ///      （见 ClipmapPmoveWorld.TraceMasked 的同一条过滤规则。）
        ///   2) **地板 = 顶面离 cfg 出生 Z 最近的实心 brush**，且其上方 standH 内无其它实心 brush。
        ///      这样 firingrange 选 -130（差 14，真实客户端实测玩家 Z=-127 ✓），
        ///      killhouse 选 4（差 120），而不会选到 17264 的天空盒或 -1496 的世界底板。
        ///   3) **origin 就在脚底**：3.19 `movement.c:14-15` 定义 `mins[2]=0 / maxs[2]=70`，
        ///      所以出生 Z 直接取地板顶面，不加任何"半身高"。
        ///
        /// cfg 点那一列站不住时，按同心方环向外找最近的能站的列（步长 64，最远 4096）。
        /// </summary>
        private double[] ComputeSpawnForMap(ClipmapPmoveWorld cm, double[] cfgSpawn)
        {
            double cx = cfgSpawn[0], cy = cfgSpawn[1], cz = cfgSpawn[2];
            if (cm == null || cm.Brushes == null || cm.Brushes.Count == 0)
                return new double[] { cx, cy, cz };

            double z;
            if (FindSpawnColumn(cm, cx, cy, cz, out z))
            {
                // [SPAWN-FIX v3 2026-11-18] ★ 用 **Pmove 自己的碰撞模型**复核地板高度。
                // 症状：killhouse 上包围盒算法选出 z=4，但 MkII 实测玩家卡在 z=-34（埋进地板）。
                // 根因：FindSpawnColumn 按 brush AABB 求顶面，而 Pmove 走 TraceMasked 的精确
                // 平面/contents 判定 —— 两者不一致时，服务端以为站在 4，实际 Pmove 让它一直下落到 -34。
                // ⇒ 以 Pmove 的 trace 结果为准，出生点与运动模型自洽。
                double gy;
                if (PmoveGroundAt(cm, cx, cy, z, out gy)) z = gy;
                return new double[] { cx, cy, z };
            }

            double bestD = double.MaxValue, bx = cx, by = cy, bz = cz;
            bool found = false;
            for (double r = 64; r <= 4096 && !found; r += 64)
            {
                const int Steps = 16;
                for (int k = 0; k < Steps; k++)
                {
                    double ang = k * (2.0 * Math.PI / Steps);
                    double sx = cx + Math.Cos(ang) * r;
                    double sy = cy + Math.Sin(ang) * r;
                    double sz;
                    if (!FindSpawnColumn(cm, sx, sy, cz, out sz)) continue;
                    double gy;
                    if (PmoveGroundAt(cm, sx, sy, sz, out gy)) sz = gy;
                    double d = (sx - cx) * (sx - cx) + (sy - cy) * (sy - cy);
                    if (d < bestD) { bestD = d; bx = sx; by = sy; bz = sz; found = true; }
                }
            }
            if (found && _log != null)
                _log.Info("MAP", "cfg 出生列站不住，改到 (" + bx.ToString("0") + "," + by.ToString("0") +
                                 ") 半径 " + Math.Sqrt(bestD).ToString("0"));
            return new double[] { bx, by, bz };
        }

        /// <summary>
        /// [MAP-DYNAMIC 2026-11-18] 完全按地图自身几何求出生点，**不依赖任何写死坐标**。
        ///
        /// 为什么必须这样：cfg 里的 spawn 是靶场的 (48,-572)。换到任何别的图，那个点都在
        /// 地图外或几何体里，从它出发的环形搜索只会找到"最近的空壳仓库"这类位置。
        /// 用户要求"不得绑死地图"，所以这里改成：扫全图包围盒 → 收集所有可站立列 →
        /// 取**周围最开阔**且高度接近中位数的那个。
        ///
        /// 判据与 Pmove 完全一致（FindSpawnColumn + PmoveGroundAt 都走同一套 contents/trace），
        /// 所以算出来的点既是"站得住"也是"运动模型认可"的。
        /// </summary>
        private double[] ComputeSpawnDynamic(ClipmapPmoveWorld cm)
        {
            if (cm == null || cm.Brushes == null || cm.Brushes.Count == 0)
                return new double[] { _cfg.Spawn[0], _cfg.Spawn[1], _cfg.Spawn[2] };

            double minX = double.MaxValue, minY = double.MaxValue;
            double maxX = double.MinValue, maxY = double.MinValue;
            foreach (ClipBrush b in cm.Brushes)
            {
                if (b == null || !b.Enabled) continue;
                if ((b.Contents & cm.ContentsMask) == 0) continue;
                double mx = b.BoundsMid.X + b.Origin.X, my = b.BoundsMid.Y + b.Origin.Y;
                double hx = b.BoundsHalf.X, hy = b.BoundsHalf.Y;
                if (mx - hx < minX) minX = mx - hx;
                if (mx + hx > maxX) maxX = mx + hx;
                if (my - hy < minY) minY = my - hy;
                if (my + hy > maxY) maxY = my + hy;
            }
            if (minX > maxX || minY > maxY)
                return new double[] { _cfg.Spawn[0], _cfg.Spawn[1], _cfg.Spawn[2] };

            const double Step = 256.0;
            var cand = new List<double[]>();                 // [x, y, z]
            var cell = new HashSet<long>();
            for (double x = minX + Step * 0.5; x <= maxX; x += Step)
            {
                for (double y = minY + Step * 0.5; y <= maxY; y += Step)
                {
                    double z;
                    if (!FindSpawnColumn(cm, x, y, 0.0, out z)) continue;
                    double gy;
                    if (PmoveGroundAt(cm, x, y, z, out gy)) z = gy;
                    cand.Add(new double[] { x, y, z });
                    cell.Add(((long)Math.Round(x / Step) << 32) ^ (uint)Math.Round(y / Step));
                }
            }
            if (cand.Count == 0)
                return new double[] { _cfg.Spawn[0], _cfg.Spawn[1], _cfg.Spawn[2] };

            // 中位高度：排除掉"掉进地下室/天花板夹层"的候选
            var zs = new List<double>();
            foreach (double[] c in cand) zs.Add(c[2]);
            zs.Sort();
            double medianZ = zs[zs.Count / 2];

            // ★ 用**候选点自身的质心**而不是包围盒中心。
            //   实测故障：killhouse 的包围盒被外围大块地面撑得极大，按包围盒中心打分时
            //   "最开阔"会选到地图外缘的空地（算出 -3951,-699），客户端卡在"设置游戏"。
            //   质心落在真正有地形的密集区，用它当基准就回到可玩范围。
            double cx = 0, cy = 0;
            foreach (double[] c in cand) { cx += c[0]; cy += c[1]; }
            cx /= cand.Count; cy /= cand.Count;

            double bestScore = double.MinValue, bx = cand[0][0], by = cand[0][1], bz = cand[0][2];
            foreach (double[] c in cand)
            {
                // 开阔度：四邻都可站 ⇒ 不在窄缝/箱体里
                int open = 0;
                long kx = (long)Math.Round(c[0] / Step), ky = (uint)Math.Round(c[1] / Step);
                if (cell.Contains((kx + 1) << 32 ^ ky)) open++;
                if (cell.Contains((kx - 1) << 32 ^ ky)) open++;
                if (cell.Contains(kx << 32 ^ (ky + 1))) open++;
                if (cell.Contains(kx << 32 ^ (ky - 1))) open++;

                double dz = Math.Abs(c[2] - medianZ);
                double dc = Math.Sqrt((c[0] - cx) * (c[0] - cx) + (c[1] - cy) * (c[1] - cy));
                // 距离项权重远大于开阔度，保证"贴着密集区、站得住"优先于"空旷"
                double score = -dc * 1000.0 - dz * 10.0 + open;
                if (score > bestScore) { bestScore = score; bx = c[0]; by = c[1]; bz = c[2]; }
            }
            if (_log != null)
                _log.Info("MAP", "动态出生点(全图扫描 " + cand.Count + " 列, 中位Z=" + medianZ.ToString("0") +
                                 ", 质心=" + cx.ToString("0") + "," + cy.ToString("0") +
                                 ") -> " + bx.ToString("0") + "," + by.ToString("0") + "," + bz.ToString("0"));
            return new double[] { bx, by, bz };
        }

        /// <summary>
        /// [SPAWN-FIX v2] 在 (x,y) 这一竖直列上找可站立的地板顶面。
        /// refZ 只用于"挑哪一层"，不影响判定；返回的 floorZ 就是玩家 origin 的 Z（脚底）。
        /// </summary>
        internal static bool FindSpawnColumn(ClipmapPmoveWorld cm, double x, double y, double refZ, out double floorZ)
        {
            floorZ = refZ;
            const double pad = 15.0;      // 玩家水平半径（3.19 movement.c:14-15 mins/maxs ±15）
            const double standH = 70.0;   // 站立高度（同上 maxs[2]=70）
            int mask = cm.ContentsMask;

            var spans = new List<double[]>();   // 覆盖该列的实心 brush 的 [z0,z1]
            var tops = new List<double>();
            foreach (ClipBrush b in cm.Brushes)
            {
                if (b == null || !b.Enabled) continue;
                if ((b.Contents & mask) == 0) continue;      // ★ 非实心一律不算
                double mx = b.BoundsMid.X + b.Origin.X;
                double my = b.BoundsMid.Y + b.Origin.Y;
                double mz = b.BoundsMid.Z + b.Origin.Z;
                double hx = b.BoundsHalf.X, hy = b.BoundsHalf.Y, hz = b.BoundsHalf.Z;
                if (x + pad <= mx - hx || x - pad >= mx + hx) continue;
                if (y + pad <= my - hy || y - pad >= my + hy) continue;
                spans.Add(new double[] { mz - hz, mz + hz });
                tops.Add(mz + hz);
            }
            if (tops.Count == 0) return false;

            double best = 0.0, bestScore = double.MaxValue;
            bool ok = false;
            foreach (double t in tops)
            {
                double z0 = t + 1.0, z1 = t + 1.0 + standH;
                bool blocked = false;
                foreach (double[] s in spans)
                {
                    if (s[0] >= z1 || s[1] <= z0) continue;
                    blocked = true; break;
                }
                if (blocked) continue;
                double score = Math.Abs(t - refZ);
                if (score < bestScore) { bestScore = score; best = t; ok = true; }
            }
            if (!ok) return false;
            floorZ = best;
            return true;
        }

        /// <summary>
        /// [SPAWN-FIX v3] 用 Pmove 的真实碰撞模型求 (x,y) 处的地面高度。
        /// 从 refZ+16 向下 trace 512 单位，玩家盒 = 3.19 movement.c 的 mins(-15,-15,0)/maxs(15,15,70)。
        /// 返回 false 表示不可站立（起点已嵌在实心内，或整段无碰撞）。
        /// </summary>
        private static bool PmoveGroundAt(ClipmapPmoveWorld cm, double x, double y, double refZ, out double groundZ)
        {
            groundZ = refZ;
            if (cm == null) return false;
            try
            {
                PmVec mins = new PmVec(-15f, -15f, 0f);
                PmVec maxs = new PmVec(15f, 15f, 70f);
                PmVec s = new PmVec((float)x, (float)y, (float)(refZ + 16.0));
                PmVec e = new PmVec((float)x, (float)y, (float)(refZ - 512.0));
                PmTrace tr;
                bool hit = cm.TraceMasked(s, e, mins, maxs, cm.ContentsMask, out tr);
                if (tr.StartSolid) return false;
                if (tr.Fraction >= 1f) return false;
                if (!hit && tr.Fraction <= 0f) return false;
                double z = s.Z + ((double)e.Z - s.Z) * tr.Fraction;
                groundZ = z;
                return true;
            }
            catch (Exception)
            {
                return false;
            }
        }

        /// <summary>把配置里的相对路径解析成真实文件：先按当前目录，再从程序目录向上 6 层找。</summary>
        private static string ResolvePath(string p)
        {
            if (string.IsNullOrEmpty(p)) return null;
            if (File.Exists(p)) return p;
            string dir = AppDomain.CurrentDomain.BaseDirectory;
            for (int i = 0; i < 6 && dir != null; i++)
            {
                string q = Path.Combine(dir, p);
                if (File.Exists(q)) return q;
                DirectoryInfo parent = Directory.GetParent(dir);
                dir = parent == null ? null : parent.FullName;
            }
            return null;
        }

        // ============================================================ 地图 / 模式
        /// <summary>
        /// 初始化地图与游戏模式。对应 CoD4x 的 SV_Map 阶段职责：确定要加载的地图、
        /// 校验其可用性、写入游戏状态。
        /// v0.1 的校验强度：地图名必须能对应到一个已知的 zone 资产（注册表或磁盘目录）。
        /// </summary>
        public bool Initialize(string mapAssetDir)
        {
            _log.Info("MAP", "=== 地图/游戏模式初始化 ===");
            _log.Info("MAP", "map=" + _cfg.MapName + " gametype=" + _cfg.GameType + " sv_maxclients=" + _cfg.MaxClients);

            // 1) 从磁盘目录登记可用于加载的 zone 资产（只登记，不解析）
            if (mapAssetDir != null && Directory.Exists(mapAssetDir))
            {
                foreach (string f in Directory.GetFiles(mapAssetDir, "*.ff"))
                    RegisterAssetFile(f);
                _log.Info("MAP", "资产目录已登记 " + RegisteredMaps.Count + " 个 .ff: " + mapAssetDir);
            }
            else
            {
                _log.Warn("MAP", "资产目录不可用（跳过磁盘登记）: " + mapAssetDir);
            }

            // 2) 校验当前地图是否可用
            bool known = _maps.ContainsKey(_cfg.MapName);
            if (!known)
                _log.Warn("MAP", "地图 " + _cfg.MapName + " 未在已登记资产中找到 —— v0.1 仍按配置启动，但" +
                                  "客户端可能因缺少地图资源而无法进入战斗");
            else
                _log.Info("MAP", "地图已解析到资产: " + _cfg.MapName + " <- " + _maps[_cfg.MapName]);

            // 3) 游戏状态
            if (!LoadGameState())
                return false;

            _log.Info("MAP", "游戏状态来源: " + GameStateSource + " (" + GameState.Length + " 字节)");

            // 4) 模式/队伍/计分
            _mode = GameMode.Create(_cfg);
            _mode.FriendlyFire = _cfg.FriendlyFire;
            FriendlyFire = _cfg.FriendlyFire;
            _log.Info("MODE", "模式: " + _mode.Describe() + " (" + _mode.RawGameType + ")");

            _log.Info("MAP", "=== 地图/游戏模式初始化完成 ===");
            return true;
        }

        /// <summary>模式事件日志（比分/胜负/波次）。</summary>
        public void LogModeEvent(string text)
        {
            _log.Info("MODE", text);
        }

        private void RegisterAssetFile(string path)
        {
            string name = Path.GetFileNameWithoutExtension(path);
            RegisteredMaps.Add(name);
            // mp_crash_tropical.ff / mp_crash_tropical_load.ff / mp_crash_tropical_const.ff
            // 只有"主体"文件（不带 _load/_const 后缀）可作为地图条目。
            if (name.EndsWith("_load", StringComparison.OrdinalIgnoreCase)) return;
            if (name.EndsWith("_const", StringComparison.OrdinalIgnoreCase)) return;
            if (!_maps.ContainsKey(name)) _maps[name] = path;

            // CODOL 的地图 zone 常带 ff_<dlc>_<map>_V<n> 前缀（见 COD OL/IIPS/IIPSDownload）。
            // 这里额外把 _V<n> 之前的部分登记为别名，便于按裸地图名匹配。
            string bare = StripVersionSuffix(name);
            if (bare != null && !_maps.ContainsKey(bare)) _maps[bare] = path;
        }

        private static string StripVersionSuffix(string name)
        {
            int i = name.LastIndexOf("_V", StringComparison.OrdinalIgnoreCase);
            if (i > 0) return name.Substring(0, i);
            return null;
        }

        private bool LoadGameState()
        {
            string p = _cfg.GameStateFile;
            if (p == null || p.Length == 0)
            {
                GameState = BuildMinimalGameState();
                GameStateSource = "内置最小 configstring 表";
                return true;
            }
            if (!Path.IsPathRooted(p))
            {
                // 相对路径：相对可执行文件所在目录
                string baseDir = AppDomain.CurrentDomain.BaseDirectory;
                string cand = Path.Combine(baseDir, p);
                if (File.Exists(cand)) p = cand;
                else if (File.Exists(Path.GetFullPath(p))) p = Path.GetFullPath(p);
            }
            if (!File.Exists(p))
            {
                _log.Error("MAP", "游戏状态文件不存在: " + p + " —— 拒绝启动（无游戏状态则客户端会停在'等待玩家数据'）");
                return false;
            }
            GameState = File.ReadAllBytes(p);
            if (GameState.Length < 16 || GameState.Length > 1100)
            {
                _log.Error("MAP", "游戏状态文件长度非法: " + GameState.Length + " (要求 16..1100)");
                return false;
            }
            GameStateSource = p;
            return true;
        }

        // ============================================================ 权威实体表
        /// <summary>在册实体数（= 占用槽位数）。</summary>
        public int EntityCount { get { return _entities.Count; } }

        /// <summary>实体表视图（**活视图**：遍历期间不要改动表；需要遍历时请先 ToArray）。</summary>
        public ICollection<PlayerState> Entities { get { return _entities.Values; } }

        /// <summary>分配最小空闲槽位（对应 CoD4x 的 freed client slot 复用）。满员返回 -1。</summary>
        public int AllocSlot()
        {
            int n = Math.Max(1, _cfg.MaxClients);
            for (int i = 0; i < n; i++) if (!_entities.ContainsKey(i)) return i;
            return -1;
        }

        /// <summary>
        /// 在指定槽位创建权威实体，并登记进实体表。
        /// 槽位越界或已被占用 -> **抛异常**：那是调用方 bug，绝不静默覆盖（静默覆盖正是实体错配的来源）。
        /// </summary>
        public PlayerState Spawn(int slot)
        {
            int n = Math.Max(1, _cfg.MaxClients);
            if (slot < 0 || slot >= n)
                throw new ArgumentOutOfRangeException("slot", "实体槽位越界: " + slot + " (sv_maxclients=" + n + ")");
            if (_entities.ContainsKey(slot))
                throw new InvalidOperationException("实体槽位已被占用，拒绝覆盖: slot=" + slot + "（必须先 Despawn）");

            PlayerState p = new PlayerState(ApplySpawnOffset(CurrentSpawn));
            p.MaxHealth = _cfg.MaxHealth;
            p.Health = p.MaxHealth;
            p.Slot = slot;
            p.EntityId = _nextEntityId++;
            p.Yaw = 0; p.Pitch = 0; p.Roll = 0;
            p.Connected = true;
            if (_mode != null)
            {
                p.Team = _mode.NextTeam(this);
                double[] sp = _mode.SelectSpawn(this, p, ref _spawnCursor);
                if (sp != null) p.Respawn(sp);
                p.SpawnProtectedUntilMs = ServerTimeMs + _mode.SpawnProtectionMs;
            }
            _entities[slot] = p;
            _log.Info("WORLD", "实体上线 slot=" + slot + " entityId=" + p.EntityId + " 在册=" + _entities.Count);
            return p;
        }

        /// <summary>
        /// 按 (slot, entityId) 精确摘除。世代不匹配 -> 什么都不做并返回 false
        /// （这正是"旧引用不得误删复用该槽位的新实体"的护栏）。
        /// </summary>
        public bool DespawnPlayer(int slot, long entityId)
        {
            PlayerState cur;
            if (!_entities.TryGetValue(slot, out cur)) return false;
            if (cur == null || cur.EntityId != entityId) return false;

            _entities.Remove(slot);
            cur.Connected = false;
            cur.Move = 0; cur.Buttons = 0;
            cur.VX = 0; cur.VY = 0; cur.VZ = 0;
            PlayersRemoved++;
            _log.Info("WORLD", "实体下线 slot=" + slot + " entityId=" + entityId +
                               " 在册=" + _entities.Count + " 累计移除=" + PlayersRemoved);
            return true;
        }

        /// <summary>便捷重载：按实体实例摘除（核对实例身份，不按字段猜测）。</summary>
        public bool DespawnPlayer(PlayerState p)
        {
            if (p == null) return false;
            return DespawnPlayer(p.Slot, p.EntityId);
        }

        /// <summary>
        /// [2026-11-18] 给出生点加上 Z 偏移（脚底 → 身体中心）。
        /// 实测：origin 放在地板顶面时客户端渲染"半截埋在地板里"，差约半个玩家盒高。
        /// </summary>
        private double[] ApplySpawnOffset(double[] s)
        {
            if (s == null) return null;
            double dz = _cfg != null ? _cfg.SpawnZOffset : 0.0;
            if (dz == 0.0) return s;
            return new double[] { s[0], s[1], s[2] + dz };
        }

        /// <summary>模式重置/管理员用：把玩家放回出生点并给出生保护。</summary>
        public void RespawnPlayer(PlayerState p)
        {
            if (p == null || !p.Connected) return;
            double[] sp = _mode != null ? _mode.SelectSpawn(this, p, ref _spawnCursor) : null;
            p.Respawn(ApplySpawnOffset(sp ?? CurrentSpawn));
            if (_mode != null) p.SpawnProtectedUntilMs = ServerTimeMs + _mode.SpawnProtectionMs;
        }

        public bool TryGetEntity(int slot, out PlayerState p)
        {
            return _entities.TryGetValue(slot, out p);
        }

        public PlayerState GetEntity(int slot)
        {
            PlayerState p;
            return _entities.TryGetValue(slot, out p) ? p : null;
        }

        public bool HasEntity(int slot) { return _entities.ContainsKey(slot); }

        /// <summary>该实体是否正是在册的槽位占有者（快照/帧推进的安全前提）。</summary>
        public bool IsCurrent(PlayerState p)
        {
            if (p == null) return false;
            PlayerState cur;
            if (!_entities.TryGetValue(p.Slot, out cur)) return false;
            return ReferenceEquals(cur, p);
        }

        /// <summary>停机清理：清空全部实体（不发包）。</summary>
        public void ClearEntities()
        {
            int n = _entities.Count;
            foreach (PlayerState p in _entities.Values)
            {
                if (p == null) continue;
                p.Connected = false;
                p.Move = 0; p.Buttons = 0;
                p.VX = 0; p.VY = 0; p.VZ = 0;
            }
            _entities.Clear();
            if (n > 0) _log.Info("WORLD", "实体表已清空（停机）移除=" + n);
        }

        /// <summary>
        /// 内置最小 configstring 表（仅在未提供 .bin 时使用）。
        /// 诚实标注：该表不是客户端已验证的 game state；参考实现只用实机抓到的
        /// firingrange-gamestate.bin（259B）。这里只保证不加载 .bin 时服务端仍能启动。
        /// </summary>
        private byte[] BuildMinimalGameState()
        {
            List<byte> b = new List<byte>();
            AddCString(b, "g_gametype");
            AddCString(b, _cfg.GameType);
            AddCString(b, "mapname");
            AddCString(b, _cfg.MapName);
            AddCString(b, "sv_hostname");
            AddCString(b, "CODOL Combat Server v0.1");
            AddCString(b, "sv_maxclients");
            AddCString(b, _cfg.MaxClients.ToString());
            return b.ToArray();
        }

        private static void AddCString(List<byte> b, string s)
        {
            byte[] t = Encoding.ASCII.GetBytes(s);
            b.AddRange(t);
            b.Add(0);
        }

        // ============================================================ 权威帧推进
        /// <summary>
        /// 推进一帧权威状态（对应 SV_Frame 的时间步进）。
        /// **只**遍历实体表（权威来源），按槽位序推进以保证确定性；不再接受外部玩家列表。
        /// </summary>
        public void Frame(double dt)
        {
            if (dt <= 0) return;
            if (dt > _cfg.MaxFrameTime) dt = _cfg.MaxFrameTime;
            ServerTimeMs += (long)Math.Round(dt * 1000.0);
            TickCount++;
            List<PlayerState> list = new List<PlayerState>(_entities.Values);
            list.Sort(delegate (PlayerState x, PlayerState y) { return x.Slot.CompareTo(y.Slot); });
            foreach (PlayerState p in list)
            {
                if (p == null || !p.Connected) continue;

                if (p.IsBot)
                {
                    if (!p.IsDead) UpdateBot(p, dt);
                    continue;
                }

                // 生命/死亡/重生由本服原生规则层决定（桥已移除，2026-12-12）。
                // [3.19 cfg] scr_player_healthregentime=5000 / healthregenrate=100 / maxhealth=100
                if (!p.IsDead && p.Health < p.MaxHealth &&
                    ServerTimeMs - p.LastDamageMs >= _cfg.HealthRegenDelayMs)
                {
                    p.RegenAccumulator += _cfg.HealthRegenRate * dt;
                    int heal = (int)p.RegenAccumulator;
                    if (heal > 0)
                    {
                        p.RegenAccumulator -= heal;
                        p.Health = Math.Min(p.MaxHealth, p.Health + heal);
                    }
                }
                else if (p.IsDead)
                {
                    p.RegenAccumulator = 0.0;
                }

                if (p.IsDead)
                {
                    p.RespawnTimer -= dt;
                    if (p.RespawnTimer <= 0.0)
                    {
                        double[] sp = _mode != null ? _mode.SelectSpawn(this, p, ref _spawnCursor) : null;
                        p.Respawn(sp ?? CurrentSpawn);
                        if (_mode != null) p.SpawnProtectedUntilMs = ServerTimeMs + _mode.SpawnProtectionMs;
                        _log.Info("COMBAT", "玩家重生 slot=" + p.Slot + " entityId=" + p.EntityId);
                    }
                    continue;
                }

                // [CLIENT-AUTH 2026-10-17] client_movement=1 时客户端本地权威：服务端不积分位置，
                // 只保留输入/视角/武器状态。位置由客户端预测(带真实碰撞/重力)决定，快照省略位置字段。
                // [2026-12-12 移除桥] 服务端积分只由 client_movement 决定（引擎宿主不再回写位置）。
                if (!_cfg.ClientAuthoritativeMovement) IntegratePlayer(p, dt);
            }
            if (_mode != null) _mode.Tick(this, dt);
        }

        /// <summary>M4：bot 的简单 AI——朝最近的玩家直线移动，进入射程后按冷却开火。</summary>
        private void UpdateBot(PlayerState bot, double dt)
        {
            if (bot.BotCooldownMs > 0) bot.BotCooldownMs = Math.Max(0, bot.BotCooldownMs - (int)Math.Round(dt * 1000.0));
            PlayerState target = null;
            double best = double.MaxValue;
            foreach (PlayerState p in _entities.Values)
            {
                if (p == null || p.IsBot || p.IsDead || !p.Connected) continue;
                double dx = p.X - bot.X, dy = p.Y - bot.Y;
                double d = dx * dx + dy * dy;
                if (d < best) { best = d; target = p; }
            }
            if (target == null) return;

            double dx2 = target.X - bot.X, dy2 = target.Y - bot.Y;
            double dist = Math.Sqrt(dx2 * dx2 + dy2 * dy2);
            if (dist > 1e-3)
            {
                bot.Yaw = (int)Math.Round(Math.Atan2(dy2, dx2) * 65536.0 / (2.0 * Math.PI));
                if (bot.Yaw < 0) bot.Yaw += 65536;
                double speed = _cfg.PveBotSpeed;
                if (dist > 250.0 && speed > 0)
                {
                    double step = Math.Min(speed * dt, dist - 200.0);
                    if (step > 0)
                    {
                        bot.X += dx2 / dist * step;
                        bot.Y += dy2 / dist * step;
                    }
                }
            }

            if (bot.BotCooldownMs == 0 && dist <= bot.BotRange)
            {
                WeaponDef def = new WeaponDef
                {
                    Id = -1, Damage = bot.BotDamage, Range = bot.BotRange, Pellets = 1,
                    FalloffStart = bot.BotRange, FalloffEnd = bot.BotRange, FalloffMin = 1.0
                };
                GameWorld.ShotResult r;
                ProcessShot(bot, def, out r);
                bot.BotCooldownMs = Math.Max(100, _cfg.PveBotAttackMs);
            }
        }

        /// <summary>M4：创建 bot 实体（槽位从 1000 起，不占用 sv_maxclients 的玩家槽）。</summary>
        public PlayerState SpawnBot(double[] pos, int team, int health)
        {
            int slot = _nextBotSlot++;
            PlayerState b = new PlayerState(pos ?? _cfg.Spawn);
            b.Slot = slot;
            b.EntityId = _nextEntityId++;
            b.Connected = true;
            b.IsBot = true;
            b.Team = team;
            b.Health = health;
            b.MaxHealth = health;
            b.BotDamage = _cfg.PveBotDamage;
            b.BotRange = _cfg.PveBotRange;
            b.BotCooldownMs = 300;
            b.Yaw = 0;
            _entities[slot] = b;
            return b;
        }

        public void DespawnBot(PlayerState bot)
        {
            if (bot == null || !bot.IsBot) return;
            PlayerState cur;
            if (_entities.TryGetValue(bot.Slot, out cur) && ReferenceEquals(cur, bot))
                _entities.Remove(bot.Slot);
            bot.Connected = false;
        }

        public int BotCount
        {
            get
            {
                int n = 0;
                foreach (PlayerState p in _entities.Values) if (p != null && p.IsBot && !p.IsDead) n++;
                return n;
            }
        }

        /// <summary>清理已死亡的 bot（波次切换时调用）。</summary>
        public void CleanupDeadBots()
        {
            List<PlayerState> dead = new List<PlayerState>();
            foreach (PlayerState p in _entities.Values)
                if (p != null && p.IsBot && p.IsDead) dead.Add(p);
            foreach (PlayerState p in dead) DespawnBot(p);
        }

        /// <summary>
        /// 射线命中判定（CODOL 碰撞胶囊体相交）：
        /// 检查从视线起点 (ox, oy, oz) 沿方向 (dirX, dirY, dirZ) 是否命中 target 的碰撞体。
        /// </summary>
        public static bool RayIntersectsPlayer(
            double ox, double oy, double oz,
            double dirX, double dirY, double dirZ,
            double maxRange,
            PlayerState target,
            out double hitDist)
        {
            bool head;
            return RayHitsPlayer(ox, oy, oz, dirX, dirY, dirZ, maxRange, target, out hitDist, out head);
        }

        /// <summary>
        /// 射线 vs 玩家圆柱体。头部区间 = [脚 + 55, 脚 + 72]（[SERVER] 近似；真实头部骨骼未取）。
        /// </summary>
        public static bool RayHitsPlayerLoc(double ox, double oy, double oz,
            double dirX, double dirY, double dirZ,
            double maxRange, PlayerState target,
            out double hitDist, out int hitLoc)
        {
            hitDist = -1.0; hitLoc = 0;
            if (target == null || target.IsDead || !target.Connected) return false;

            const double radius = 15.0;
            const double height = 72.0;

            double dx = ox - target.X;
            double dy = oy - target.Y;
            double a = dirX * dirX + dirY * dirY;
            if (a < 1e-6) return false;
            double b = 2.0 * (dx * dirX + dy * dirY);
            double c = dx * dx + dy * dy - radius * radius;
            double disc = b * b - 4.0 * a * c;
            if (disc < 0) return false;
            double sqrtDisc = Math.Sqrt(disc);
            double t = (-b - sqrtDisc) / (2.0 * a);
            if (t < 0) t = (-b + sqrtDisc) / (2.0 * a);
            if (t < 0 || t > maxRange) return false;
            double hitZ = oz + dirZ * t;
            if (hitZ >= target.Z && hitZ <= target.Z + height)
            {
                hitDist = t;
                hitLoc = HitLocFromZ(target, hitZ);
                return true;
            }
            return false;
        }

        public static bool RayHitsPlayer(
            double ox, double oy, double oz,
            double dirX, double dirY, double dirZ,
            double maxRange,
            PlayerState target,
            out double hitDist,
            out bool headshot)
        {
            hitDist = -1.0;
            headshot = false;
            if (target == null || target.IsDead || !target.Connected) return false;

            const double radius = 15.0;
            const double height = 72.0;
            const double headStart = 55.0;

            double dx = ox - target.X;
            double dy = oy - target.Y;

            double a = dirX * dirX + dirY * dirY;
            if (a < 1e-6) return false;

            double b = 2.0 * (dx * dirX + dy * dirY);
            double c = dx * dx + dy * dy - radius * radius;

            double disc = b * b - 4.0 * a * c;
            if (disc < 0) return false;

            double sqrtDisc = Math.Sqrt(disc);
            double t = (-b - sqrtDisc) / (2.0 * a);
            if (t < 0) t = (-b + sqrtDisc) / (2.0 * a);
            if (t < 0 || t > maxRange) return false;

            double hitZ = oz + dirZ * t;
            if (hitZ >= target.Z && hitZ <= target.Z + height)
            {
                hitDist = t;
                headshot = hitZ >= target.Z + headStart;
                return true;
            }
            return false;
        }

        public PlayerState FindTargetInLineOfSight(PlayerState shooter, double maxRange, out double hitDist)
        {
            hitDist = -1.0;
            if (shooter == null || shooter.IsDead) return null;

            double yawRad = shooter.Yaw * (2.0 * Math.PI / 65536.0);
            double pitchRad = shooter.Pitch * (2.0 * Math.PI / 65536.0);

            double cosPitch = Math.Cos(pitchRad);
            double dirX = Math.Cos(yawRad) * cosPitch;
            double dirY = Math.Sin(yawRad) * cosPitch;
            double dirZ = -Math.Sin(pitchRad);

            const double eyeHeight = 60.0;
            double ox = shooter.X;
            double oy = shooter.Y;
            double oz = shooter.Z + eyeHeight;

            PlayerState bestTarget = null;
            double closestDist = double.MaxValue;

            foreach (PlayerState other in _entities.Values)
            {
                if (other == null || ReferenceEquals(other, shooter)) continue;
                double dist;
                if (RayIntersectsPlayer(ox, oy, oz, dirX, dirY, dirZ, maxRange, other, out dist))
                {
                    if (dist < closestDist)
                    {
                        closestDist = dist;
                        bestTarget = other;
                    }
                }
            }

            if (bestTarget != null)
            {
                hitDist = closestDist;
                return bestTarget;
            }
            return null;
        }

        /// <summary>
        /// 权威射击结算：扣除生命值并判定击杀。
        /// </summary>
        public bool ProcessWeaponFire(PlayerState shooter, int baseDamage, double range = 8192.0)
        {
            ShotResult r;
            return ProcessShot(shooter, baseDamage, range, out r);
        }

        /// <summary>单次射击的结算结果（自测/日志用）。</summary>
        public struct ShotResult
        {
            public bool Hit;
            public bool WorldBlocked;
            public int VictimSlot;
            public double Distance;
            public int Damage;
            public bool Headshot;
            public int HitLoc;          // 0..17（HYP 索引，见 HitLocFromZ）
            public int WorldEntity;
        }

        // ---- [SERVER] 战斗调参（客户端不提供这些值，服务端权威定义） ----
        public double HeadshotMultiplier = 1.5;

        public double DamageFalloffStart = 1500.0;
        public double DamageFalloffEnd = 8192.0;
        public double DamageFalloffMin = 0.5;
        public bool FriendlyFire = false;

        /// <summary>
        /// [RE] 射击从眼睛出发、沿 yaw/pitch 方向；先做世界 contents=Bullet 的 trace（墙挡枪），
        /// 再找最近玩家圆柱体（头/躯干分区）。只有玩家命中距离 &lt; 世界命中距离才结算。
        /// </summary>
        /// <summary>按命中高度映射 18 部位索引（HYP：canonical hitLoc_t 顺序，圆柱体不可分左右时取右/平均）。</summary>
        private static int HitLocFromZ(PlayerState t, double hitZ)
        {
            double h = (hitZ - t.Z) / 72.0;
            if (h >= 0.76) return 2;      // HEAD
            if (h >= 0.72) return 3;      // NECK
            if (h >= 0.55) return 4;      // TORSO_UPPER
            if (h >= 0.36) return 5;      // TORSO_LOWER
            if (h >= 0.20) return 12;     // 右大腿（左右不可分，取右）
            if (h >= 0.06) return 13;     // 右小腿
            return 14;                    // 右脚
        }

        /// <summary>
        /// 3.19 服务端权威伤害曲线（wave4）：6 锚点 (d10@r0 … d24@r5) 分段线性；
        /// 再按 a30 缩放（a30==0 视为非 hitscan，不乘）与 18 部位倍率。
        /// 数据不全时回退到旧线性 Falloff 参数。
        /// </summary>
        /// <summary>连杀奖励档位：streak 达到的最高阈值索引+1（0=未达任何阈值）。服务器权威。</summary>
        public static int ComputeKillstreakAward(int[] thresholds, int streak)
        {
            // 顺序无关、忽略非正阈值：返回"已跨过的阈值个数"（=奖励档位）。
            int a = 0;
            if (thresholds != null)
                for (int i = 0; i < thresholds.Length; i++)
                    if (thresholds[i] > 0 && streak >= thresholds[i]) a++;
            return a;
        }
        private int ComputeKillstreakAward(int streak)
        {
            return ComputeKillstreakAward(_cfg != null ? _cfg.KillstreakThresholds : null, streak);
        }

        public static int ComputeBulletDamage(WeaponDef def, double dist, int hitLoc,
                                              double fallbackStart, double fallbackEnd, double fallbackMin,
                                              double fallbackHeadMult)
        {
            if (def == null) return 0;
            int[] ep = def.DamageEndpoints;
            double[] rg = def.DamageRanges;
            bool hasCurve = false;
            if (ep != null && rg != null)
            {
                for (int i = 0; i < ep.Length && i < rg.Length; i++)
                    if (ep[i] > 0 && rg[i] > 0) { hasCurve = true; break; }
            }
            if (!hasCurve)
            {
                double falloff = 1.0;
                if (dist > fallbackStart && fallbackEnd > fallbackStart)
                {
                    double t = (dist - fallbackStart) / (fallbackEnd - fallbackStart);
                    falloff = 1.0 - t * (1.0 - fallbackMin);
                    if (falloff < fallbackMin) falloff = fallbackMin;
                }
                int baseDmg = def.Damage > 0 ? def.Damage : def.DamageEndpoints[0];
                bool head = hitLoc == 1 || hitLoc == 2;
                int dmg0 = (int)Math.Round(baseDmg * falloff * (head ? fallbackHeadMult : 1.0));
                return dmg0 < 1 ? (baseDmg > 0 ? 1 : 0) : dmg0;
            }

            // 有效锚点：伤害>0、距离>0、距离严格递增。
            double[] pr = new double[6];
            int[] pd = new int[6];
            int n = 0;
            double last = -1;
            for (int i = 0; i < 6; i++)
            {
                if (ep[i] > 0 && rg[i] > 0 && rg[i] > last)
                {
                    pr[n] = rg[i]; pd[n] = ep[i]; last = rg[i]; n++;
                }
            }
            if (n == 0) return 0;
            int d;
            if (dist <= pr[0]) d = pd[0];
            else if (dist >= pr[n - 1]) d = pd[n - 1];
            else
            {
                d = pd[n - 1];
                for (int i = 0; i < n - 1; i++)
                {
                    if (dist >= pr[i] && dist <= pr[i + 1])
                    {
                        double t = (dist - pr[i]) / (pr[i + 1] - pr[i]);
                        d = (int)(pd[i] + (pd[i + 1] - pd[i]) * t);   // 截断，镜像 cvttsd2si
                        break;
                    }
                }
            }
            double s = (def.DamageScales != null && def.DamageScales.Length > 0) ? def.DamageScales[0] : 1.0;
            if (s != 0.0) d = (int)(d * s);
            double loc = (def.HitMultipliers != null && hitLoc >= 0 && hitLoc < def.HitMultipliers.Length)
                         ? def.HitMultipliers[hitLoc] : 1.0;
            if (loc == 0.0) loc = 1.0;
            d = (int)(d * loc);
            return d < 1 ? 1 : d;
        }

        public bool ProcessShot(PlayerState shooter, int baseDamage, double range, out ShotResult r)
        {
            double dirX, dirY, dirZ;
            EyeDirection(shooter, out dirX, out dirY, out dirZ);
            WeaponDef tmp = new WeaponDef();
            tmp.Damage = baseDamage;
            tmp.DamageEndpoints[0] = baseDamage;
            tmp.Range = range;
            tmp.FalloffStart = DamageFalloffStart;
            tmp.FalloffEnd = DamageFalloffEnd;
            tmp.FalloffMin = DamageFalloffMin;
            tmp.HeadshotMultiplier = HeadshotMultiplier;
            return ProcessRay(shooter, tmp, dirX, dirY, dirZ, out r);
        }

        /// <summary>按武器定义开火（damage/range/falloff/headshot/pellets/spread 都来自 WeaponRegistry）。</summary>
        public bool ProcessShot(PlayerState shooter, WeaponDef def, out ShotResult r)
        {
            r = new ShotResult();
            r.VictimSlot = -1;
            r.WorldEntity = -1;
            if (def == null) return false;

            int pellets = Math.Max(1, def.Pellets);
            // [RE] 0x427C20/0x41B8C0：ADS 与腰射使用不同散布（+0x830 / +0x82C）。
            double spreadDeg = shooter.AimFraction >= 0.5 ? def.SpreadAdsDeg : def.SpreadDeg;
            bool anyHit = false;
            ShotResult agg = new ShotResult { VictimSlot = -1, WorldEntity = -1 };
            int shotIndex = ++shooter.ShotCount;
            for (int i = 0; i < pellets; i++)
            {
                double yawOff = 0.0, pitchOff = 0.0;
                if (spreadDeg > 0.0)
                {
                    // 确定性伪随机（同一个玩家/同一发序号可复现），单位：度。
                    uint seed = (uint)(shooter.EntityId * 1664525L + shotIndex * 1013904223L + i * 2654435761L);
                    seed = seed * 1664525u + 1013904223u;
                    double u1 = (seed >> 8) / 16777216.0;
                    seed = seed * 1664525u + 1013904223u;
                    double u2 = (seed >> 8) / 16777216.0;
                    yawOff = spreadDeg * (2.0 * u1 - 1.0);
                    pitchOff = spreadDeg * (2.0 * u2 - 1.0);
                }
                double yawRad = shooter.Yaw * (2.0 * Math.PI / 65536.0) + yawOff * Math.PI / 180.0;
                double pitchRad = shooter.Pitch * (2.0 * Math.PI / 65536.0) + pitchOff * Math.PI / 180.0;
                double cosP = Math.Cos(pitchRad);
                double dx = Math.Cos(yawRad) * cosP;
                double dy = Math.Sin(yawRad) * cosP;
                double dz = -Math.Sin(pitchRad);
                ShotResult one;
                if (ProcessRay(shooter, def, dx, dy, dz, out one))
                {
                    anyHit = true;
                    agg.Hit = true;
                    agg.VictimSlot = one.VictimSlot;
                    agg.Distance = one.Distance;
                    agg.Damage += one.Damage;
                    agg.Headshot |= one.Headshot;
                }
                agg.WorldBlocked |= one.WorldBlocked;
            }
            r = agg;
            return anyHit;
        }

        private static void EyeDirection(PlayerState shooter, out double dirX, out double dirY, out double dirZ)
        {
            double yawRad = shooter.Yaw * (2.0 * Math.PI / 65536.0);
            double pitchRad = shooter.Pitch * (2.0 * Math.PI / 65536.0);
            double cosPitch = Math.Cos(pitchRad);
            dirX = Math.Cos(yawRad) * cosPitch;
            dirY = Math.Sin(yawRad) * cosPitch;
            dirZ = -Math.Sin(pitchRad);
        }

        private bool ProcessRay(PlayerState shooter, WeaponDef def,
                                double dirX, double dirY, double dirZ, out ShotResult r)
        {
            r = new ShotResult();
            r.VictimSlot = -1;
            r.WorldEntity = -1;
            if (shooter == null || shooter.IsDead || !shooter.Connected) return false;

            const double eyeHeight = 60.0;
            double ox = shooter.X, oy = shooter.Y, oz = shooter.Z + eyeHeight;

            // ---- 世界遮挡（子弹 mask；playerclip 不挡子弹）----
            double range = def.Range > 0 ? def.Range : 8192.0;
            float worldDist = (float)range;
            if (_pmWorld != null)
            {
                PmVec s = new PmVec((float)ox, (float)oy, (float)oz);
                PmVec e = new PmVec((float)(ox + dirX * range), (float)(oy + dirY * range), (float)(oz + dirZ * range));
                PmTrace wt;
                if (_pmWorld.Trace(s, e, PmVec.Zero, PmVec.Zero, out wt))
                {
                    worldDist = wt.Fraction * (float)range;
                    r.WorldEntity = wt.EntityNum;
                }
            }
            if (worldDist < (float)range) r.WorldBlocked = true;

            // ---- 最近玩家 ----
            PlayerState best = null;
            double bestDist = double.MaxValue;
            int bestLoc = 0;
            foreach (PlayerState other in _entities.Values)
            {
                if (other == null || ReferenceEquals(other, shooter) || other.IsDead || !other.Connected) continue;
                if (!FriendlyFire && shooter.Team >= 0 && other.Team == shooter.Team) continue;
                double d;
                int loc;
                if (RayHitsPlayerLoc(ox, oy, oz, dirX, dirY, dirZ, range, other, out d, out loc) && d < bestDist)
                {
                    bestDist = d;
                    best = other;
                    bestLoc = loc;
                }
            }

            if (best == null || bestDist >= worldDist) return false;

            // 出生保护
            if (best.SpawnProtectedUntilMs > ServerTimeMs)
            {
                _log.Info("COMBAT", "命中被出生保护吸收: slot=" + best.Slot);
                return false;
            }

            int damage = ComputeBulletDamage(def, bestDist, bestLoc,
                def.FalloffStart, def.FalloffEnd, def.FalloffMin, def.HeadshotMultiplier);

            best.LastDamageMs = ServerTimeMs;
            bool lethal = best.TakeDamage(damage, shooter);
            if (lethal)
            {
                shooter.Score += 100;
                shooter.KillstreakAward = ComputeKillstreakAward(shooter.KillStreak);   // 连杀奖励档位(服务器权威)
                if (_mode != null) _mode.OnKill(this, shooter, best);
            }

            r.Hit = true;
            r.VictimSlot = best.Slot;
            r.Distance = bestDist;
            r.Damage = damage;
            r.Headshot = (bestLoc == 1 || bestLoc == 2);
            r.HitLoc = bestLoc;

            _log.Info("COMBAT", "射击命中 slot=" + shooter.Slot + " -> slot=" + best.Slot +
                                " 伤害=" + damage + (bestLoc == 1 || bestLoc == 2 ? "(头)" : "") +
                                " 距离=" + bestDist.ToString("0.0", System.Globalization.CultureInfo.InvariantCulture) +
                                (lethal ? " [击杀]" : "") +
                                " 剩余生命=" + best.Health);
            return true;
        }

        /// <summary>
        /// 单玩家权威积分。
        ///
        /// 水平（默认 movement_model=captured，逐行对齐 REF_LOBBY_KIT/battle_server.py:679-699 的实录运动学）：
        ///   由 usercmd 的 move 位与 yaw 求**瞬时**速度（对角方向归一到 1/√2），再 P += V*dt。
        ///   实录参考实现**没有**加速度/摩擦项 —— 因此默认路径不得引入任何工程逼近系数；
        ///   仅当显式 movement_model=smooth 时才走旧的一阶逼近（非实录常数，实验用）。
        ///
        /// 竖直（默认 vertical_sim=off）：实录参考实现**从不**改写 Z（pos_z 恒为出生值），
        ///   故默认不模拟重力/跳跃（JUMP 位被忽略，Z 保持出生平面）。
        ///   仅当显式 vertical_sim=on 时才用配置的 gravity/jump_velocity 积分（非实录常数，实验用）。
        /// </summary>
        public void IntegratePlayer(PlayerState p, double dt)
        {
            if (_cfg.PmoveMovement)
            {
                IntegratePmove(p, dt);
                return;
            }

            double wantX, wantY;
            ComputeMoveVelocity(p, out wantX, out wantY);

            // [MOVEFIX-DIAG] 诊断日志：确认 move 位和速度是否非零
            if (p.Move != 0 || wantX != 0 || wantY != 0)
            {
                _log.Info("MOVE", "slot=" + p.Slot + " move=0x" + p.Move.ToString("X") +
                          " want=" + wantX.ToString("0.0") + "," + wantY.ToString("0.0") +
                          " yaw=" + p.Yaw + " pos=" + p.X.ToString("0.0") + "," + p.Y.ToString("0.0"));
            }

            if (_cfg.CapturedMovement)
            {
                // 实录运动学：速度是当前输入的瞬时函数（move=0 时立即为 0，无惯性/摩擦）。
                p.VX = wantX;
                p.VY = wantY;
            }
            else
            {
                const double accel = 10.0;   // 逼近系数（1/s），非实录常数，仅 smooth 实验模型使用
                double k = 1.0 - Math.Exp(-accel * dt);
                p.VX += (wantX - p.VX) * k;
                p.VY += (wantY - p.VY) * k;
                if (wantX == 0 && wantY == 0 && Math.Abs(p.VX) < 1e-3 && Math.Abs(p.VY) < 1e-3)
                {
                    p.VX = 0; p.VY = 0;
                }
            }

            p.X += p.VX * dt;
            p.Y += p.VY * dt;

            // 竖直：默认不模拟（不动 Z / VZ，保持实录行为）；显式开关才积分。
            if (_cfg.VerticalSim) IntegrateVertical(p, dt);
        }

        /// <summary>
        /// 由 move 位 + yaw（可选 dir_bias 标定）求期望水平速度，与参考实现同一套换算：
        ///   vx = (cos(yaw)*fwd + sin(yaw)*right) * WalkSpeed * norm
        ///   vy = (sin(yaw)*fwd - cos(yaw)*right) * WalkSpeed * norm
        /// 对角（前后 + 左右同时按）归一到 1/√2，使速度大小恒为 WalkSpeed。
        /// </summary>
        private void ComputeMoveVelocity(PlayerState p, out double vx, out double vy)
        {
            int fwd = ((p.Move & 1) != 0 ? 1 : 0) - ((p.Move & 2) != 0 ? 1 : 0);
            int right = ((p.Move & 4) != 0 ? 1 : 0) - ((p.Move & 8) != 0 ? 1 : 0);
            if (_cfg.FlipStrafeX) right = -right;  // [DIR-STRAFE] 客户端 A/D 语义与 bit4/bit8 相反

            double yawRad = p.Yaw * (2.0 * Math.PI / 65536.0);
            if (_cfg.DirBias != null)
            {
                double yd = (p.Yaw >= 32768 ? p.Yaw - 65536 : p.Yaw) * 360.0 / 65536.0;
                yawRad = (yd * _cfg.DirBias[1] + _cfg.DirBias[0]) * Math.PI / 180.0;
            }
            double norm = (fwd != 0 && right != 0) ? Math.Sqrt(0.5) : 1.0;

            vx = (Math.Cos(yawRad) * fwd + Math.Sin(yawRad) * right) * _cfg.WalkSpeed * norm;
            vy = (Math.Sin(yawRad) * fwd - Math.Cos(yawRad) * right) * _cfg.WalkSpeed * norm;
            if (_cfg.FlipMoveY) vy = -vy;  // [DIR-YFLIP] 客户端东西方向与 +Y 相反
        }

        /// <summary>
        /// [2026-11-15] movement_model=pmove：把移动交给自研共享模拟层（Pmove.cs）。
        /// 输入只来自服务端已有的权威字段（Move 位 / Buttons / Yaw），不做客户端中继。
        /// 与 captured 模型的差别：有惯性、有摩擦/重力、贴地由 trace 判定。
        /// 注意：FlipMoveY / FlipStrafeX 这两个"实录标定"开关是对 captured 模型的方向补偿；
        /// pmove 走引擎坐标系，如果仍不匹配应当改 Pmove 的视角换算，而不是在输出上取反。
        /// </summary>
        private void IntegratePmove(PlayerState p, double dt)
        {
            // [DIR 2026-11-18] ★ 本路径**不做任何方向翻转**。
            //
            // 症状：用户实机反馈「W/S 正确，A/D 相反」。根因就是这里曾经 `if (_cfg.FlipStrafeX)
            // rightBits = -rightBits;` —— FlipStrafeX / FlipMoveY 是 **captured 路径**的实录标定开关，
            // 被搬进 pmove 路径后只生效了一半（FlipMoveY 在本路径从未使用），于是刚好造成
            // 「前后对、左右反」。
            //
            // 判据：Pmove.Move 的 wishdir 公式
            //   wishdir = (cos*fwd + sin*right, sin*fwd - cos*right)
            // 与**有可玩正样本**的参考实现 REF_LOBBY_KIT/battle_server.py:696-697 逐字相同，
            // 且参考实现不加任何翻转：
            //   vel_x = (cos(yaw_r)*forward + sin(yaw_r)*right) * 190 * norm
            //   vel_y = (sin(yaw_r)*forward - cos(yaw_r)*right) * 190 * norm
            // ⇒ pmove 路径保持公式原样即可，翻转交给 captured 路径的配置项。
            int fwdBits = ((p.Move & 1) != 0 ? 1 : 0) - ((p.Move & 2) != 0 ? 1 : 0);
            int rightBits = ((p.Move & 4) != 0 ? 1 : 0) - ((p.Move & 8) != 0 ? 1 : 0);

            PmoveCmd c = new PmoveCmd();
            c.Forward = (sbyte)(fwdBits * 127);
            c.Right = (sbyte)(rightBits * 127);
            // ★★★ [DIR 2026-11-18] pmove 路径也必须做 yaw 标定。
            //   实测症状：面向北时 WASD 方向正确，一旋转视角方向就乱。
            //   3.19 源码（CODOL_SERVER_319_20261021）的标定是 dir_bias = 0 -2：
            //     "客户端 yaw 单位=32768/圈(非65536) 且符号相反"，三件套缺一就全错。
            //   之前 dir_bias 只喂给 captured 路径，pmove 一直用原始 yaw ⇒ 只有 yaw=0 对得上。
            int yawOut = p.Yaw;
            if (_cfg.DirBias != null && _cfg.DirBias.Length >= 2)
            {
                double yd = (p.Yaw >= 32768 ? p.Yaw - 65536 : p.Yaw) * 360.0 / 65536.0;
                double deg = yd * _cfg.DirBias[1] + _cfg.DirBias[0];
                yawOut = (int)Math.Round(deg * 65536.0 / 360.0) & 0xFFFF;
            }
            c.Yaw = yawOut;
            c.Buttons = p.Buttons;
            c.ServerTimeMs = (int)ServerTimeMs;

            bool jump = (p.Buttons & 0x400) != 0;
            c.Up = jump ? (sbyte)127 : (sbyte)0;

            p.Pm.PmType = p.IsDead ? PmTypes.Dead : PmTypes.Player;
            p.Pm.SpeedInt = (int)Math.Round(_cfg.WalkSpeed);
            p.Pm.GravityInt = (int)Math.Round(_cfg.Gravity);
            p.Pm.Origin = new PmVec((float)p.X, (float)p.Y, (float)p.Z);
            // 快照/武器机积分出的 ADS 比例反向喂给 Pmove（避免 Pmove 自己用 HYP 速率另算一份）。
            p.Pm.AdsFraction = (float)p.AimFraction;

            Pmove.SingleStep(p.Pm, ref c, _pmWorld, _pmTune, (float)dt);

            p.X = p.Pm.Origin.X; p.Y = p.Pm.Origin.Y; p.Z = p.Pm.Origin.Z;
            p.VX = p.Pm.Velocity.X; p.VY = p.Pm.Velocity.Y; p.VZ = p.Pm.Velocity.Z;
            p.OnGround = p.Pm.OnGround;
        }

        /// <summary>
        /// 竖直积分（**仅** vertical_sim=on 时调用；其中 gravity/jump_velocity 不是实录常数）。
        /// 出生平面兜底是因为本工程**没有**地图 BSP/Clip 碰撞数据（真实碰撞规则未解）。
        /// </summary>
        private void IntegrateVertical(PlayerState p, double dt)
        {
            // [JUMPFIX 2026-10-17] 跳跃按钮 = 0x400（CODOL 实测: usercmd button 0x400 -> pm_flags 0x2000）
            if (p.OnGround && (p.Buttons & 0x400) != 0)
            {
                p.VZ = _cfg.JumpVelocity;
                p.OnGround = false;
            }
            p.VZ -= _cfg.Gravity * dt;
            p.Z += p.VZ * dt;

            double groundZ = _cfg.Spawn[2];
            if (p.Z <= groundZ)
            {
                p.Z = groundZ;
                if (p.VZ < 0) p.VZ = 0;
                p.OnGround = true;
            }
        }

    }
}
