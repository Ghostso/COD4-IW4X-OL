using System;
using Codol.Combat.Engine;

namespace Codol.Combat
{
    public static partial class SelfTest
    {
        internal static void SectionRealClipmap()
        {
            Try("R: 真实 mp_firingrange clipmap（.ff 解出）", delegate
            {
                string path = FindUp("config\\maps\\mp_firingrange_clipmap.json");
                if (path == null)
                {
                    Console.WriteLine("  [skip] R: 未找到 config/maps/mp_firingrange_clipmap.json");
                    return;
                }
                ClipmapPmoveWorld cm = ClipmapPmoveWorld.Load(path);
                Check(cm.Brushes.Count == 7909 && cm.PlaneBrushCount + cm.BoxBrushCount == 7909,
                    "R1: 7909 个 brush（解析自 type-15 clipmap）",
                    "planes=" + cm.PlaneBrushCount + " boxes=" + cm.BoxBrushCount);

                int bp = cm.BlockingBrushCount(ClipContents.PlayerSolid);
                int bb = cm.BlockingBrushCount(ClipContents.Bullet);
                Check(bp == 2934 && bb == 6564,
                    "R2: contents 过滤：挡玩家 2934 / 挡子弹 6564",
                    "player=" + bp + " bullet=" + bb);

                cm.EnsureTree();
                Check(cm.TreeBrushes == cm.Brushes.Count && cm.TreeNodes > 0,
                    "R3: BVH 建树覆盖全部 brush",
                    "nodes=" + cm.TreeNodes + " brushes=" + cm.TreeBrushes);

                ClipBrush b0 = cm.Brushes[0];
                Check(b0.Planes != null && b0.Planes.Count > 0 &&
                      (b0.Contents & ClipContents.PlayerSolid) != 0 &&
                      (b0.Contents & ClipContents.Bullet) == 0 &&
                      ClipmapPmoveWorld.ContainsPoint(b0, b0.BoundsMid),
                    "R4: brush#0 = 玩家 clip（挡玩家/不挡子弹，中心点在内部）",
                    "contents=0x" + ((uint)b0.Contents).ToString("X8") +
                    " planes=" + (b0.Planes == null ? 0 : b0.Planes.Count));

                PmVec start = new PmVec(b0.BoundsMid.X, b0.BoundsMid.Y,
                                        b0.BoundsMid.Z + b0.BoundsHalf.Z + 64f);
                PmVec end = new PmVec(b0.BoundsMid.X, b0.BoundsMid.Y,
                                      b0.BoundsMid.Z - b0.BoundsHalf.Z - 64f);
                // 隔离 brush#0：真实地图里同一位置可能叠着多个 brush，先关掉其它 brush，
                // 验证"这条 trace 确实被 brush#0 的平面挡住"。
                for (int i = 1; i < cm.Brushes.Count; i++) cm.Brushes[i].Enabled = false;
                PmTrace tr;
                bool hit = cm.TraceMasked(start, end, PmVec.Zero, PmVec.Zero,
                                          ClipContents.PlayerSolid, out tr);
                for (int i = 1; i < cm.Brushes.Count; i++) cm.Brushes[i].Enabled = true;
                Check(hit && !tr.StartSolid && tr.Fraction > 0f && tr.Fraction < 1f,
                    "R5: 玩家 trace 穿过 brush#0 的包围盒时命中",
                    "fraction=" + tr.Fraction.ToString("0.###") + " solid=" + tr.StartSolid);

                // 默认出生点 (48,-572,-116) 是否在 solid 里：用玩家的 mins/maxs 做 trace。
                PmoveTuning tune = new PmoveTuning();
                PmVec spawn = new PmVec(48f, -572f, -116f);
                PmTrace sr;
                cm.TraceMasked(spawn, new PmVec(spawn.X, spawn.Y, spawn.Z - 1f),
                               tune.Mins, tune.Maxs, ClipContents.PlayerSolid, out sr);
                Check(!sr.StartSolid,
                    "R6: 默认出生点不在 solid brush 内",
                    "start_solid=" + sr.StartSolid + " fraction=" + sr.Fraction.ToString("0.###"));

                // ---- terrain 三角形（type-15 扩展数组，wave3） ----
                Check(cm.Terrain != null && cm.Terrain.V.Length == 11126 &&
                      cm.Terrain.T.Length == 18657 * 3,
                    "R7: terrain 顶点/三角形计数 11126/18657",
                    cm.Terrain == null ? "terrain=null" :
                    ("v=" + cm.Terrain.V.Length + " t=" + (cm.Terrain.T.Length / 3)));

                bool triOk = true;
                if (cm.Terrain != null)
                {
                    for (int i = 0; i < cm.Terrain.T.Length; i++)
                        if (cm.Terrain.T[i] < 0 || cm.Terrain.T[i] >= cm.Terrain.V.Length)
                        { triOk = false; break; }
                }
                Check(triOk, "R8: terrain 三角形索引全部在顶点范围内", null);

                PmVec down = new PmVec(spawn.X, spawn.Y, spawn.Z - 80f);
                PmTrace tr2;
                bool th = cm.TraceMasked(spawn, down, tune.Mins, tune.Maxs,
                                         ClipContents.PlayerSolid, out tr2);
                Check(th && !tr2.StartSolid && tr2.Fraction > 0f && tr2.Fraction < 1f,
                    "R9: 出生点向下 trace 命中 terrain",
                    "fraction=" + tr2.Fraction.ToString("0.###") +
                    " nz=" + tr2.Normal.Z.ToString("0.###"));

                // ---- R10..R13：出生点地板判定（[SPAWN-FIX v2] 2026-11-18） ----
                // 铁证：firingrange 在 cfg 点 (48,-572) 这一列的实心地板顶面是 -130，
                // 真实客户端读到的玩家 origin Z = -127.0（脚底 origin，3.19 movement.c:14-15
                // mins[2]=0/maxs[2]=70）⇒ 出生 Z 必须取地板顶面，不是"最低 brush 底面+24"。
                double fz;
                bool ok = GameWorld.FindSpawnColumn(cm, 48.0, -572.0, -116.0, out fz);
                Check(ok && Math.Abs(fz - (-130.0)) < 0.5,
                    "R10: firingrange (48,-572) 地板 = -130（实心 brush 顶面）", "floorZ=" + fz);

                // 旧 v1 算法的结果（全图最低 brush 底面 +1 +24）必须明显更低 ——
                // 这就是"每次都出生在地下"的根因，用它做反向断言防止回退。
                double minZ = double.MaxValue;
                foreach (ClipBrush sb in cm.Brushes)
                {
                    if (sb == null || !sb.Enabled) continue;
                    minZ = Math.Min(minZ, sb.BoundsMid.Z + sb.Origin.Z - sb.BoundsHalf.Z);
                }
                double v1SpawnZ = minZ + 1.0 + 24.0;
                Check(v1SpawnZ < fz - 500.0,
                    "R11: 旧 v1 算法(z=" + v1SpawnZ.ToString("0") + ")比真实地板低 500+ ⇒ 回退会被抓到",
                    "v1=" + v1SpawnZ.ToString("0") + " v2=" + fz.ToString("0"));

                // 非实心 brush 不得产生候选：killhouse 的 z[-385..-384] 是 contents=0x800，
                // 若被计入就会把出生点拉回地下。
                bool anyNonSolidChosen = false;
                foreach (ClipBrush nb in cm.Brushes)
                {
                    if (nb == null || !nb.Enabled) continue;
                    if ((nb.Contents & cm.ContentsMask) != 0) continue;
                    double nz = nb.BoundsMid.Z + nb.Origin.Z + nb.BoundsHalf.Z;
                    if (Math.Abs(nz - fz) < 0.01) anyNonSolidChosen = true;
                }
                Check(!anyNonSolidChosen,
                    "R12: 选中的地板一定是实心 brush（contents & PlayerSolid != 0）", null);

                // 换图后必须重算：killhouse 同一列的地板是 z=4，与 firingrange 的 -130 不同。
                string kh = FindUp("config\\maps\\mp_killhouse_sh_clipmap.json");
                if (kh != null)
                {
                    ClipmapPmoveWorld cm2 = ClipmapPmoveWorld.Load(kh);
                    double kz;
                    bool ok2 = GameWorld.FindSpawnColumn(cm2, 48.0, -572.0, -116.0, out kz);
                    Check(ok2 && Math.Abs(kz - 4.0) < 0.5,
                        "R13: killhouse (48,-572) 地板 = 4（与 firingrange 不同 ⇒ 必须按图重算）",
                        "floorZ=" + kz);
                }
                else
                {
                    Console.WriteLine("  [skip] R13: 未找到 mp_killhouse_sh clipmap");
                }
            });
        }
    }
}
