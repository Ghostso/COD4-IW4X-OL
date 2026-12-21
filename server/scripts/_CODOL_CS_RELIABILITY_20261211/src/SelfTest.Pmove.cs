// CODOL Combat Server v0.1 -- 自测分节 14：共享模拟层（Pmove）
//
// 只验证"我们用自研实现复现出的结构"是否自洽、是否与反解里读到的判据/公式一致；
// 不代表客户端行为已对齐（那需要 oracle）。每个断言都注明它对应里程碑 2/3 的哪条证据。
using System;
using Codol.Combat.Engine;

namespace Codol.Combat
{
    public static partial class SelfTest
    {
        private const float PmEps = 0.001f;

        /// <summary>从当前目录向上最多 6 层找相对路径（自测从 build/bin 启动）。</summary>
        private static string FindUp(string rel)
        {
            string dir = AppDomain.CurrentDomain.BaseDirectory;
            for (int i = 0; i < 6 && dir != null; i++)
            {
                string p = System.IO.Path.Combine(dir, rel);
                if (System.IO.File.Exists(p)) return p;
                System.IO.DirectoryInfo di = System.IO.Directory.GetParent(dir);
                dir = di == null ? null : di.FullName;
            }
            return null;
        }

        private static PmoveCmd Cmd(sbyte fwd, sbyte right, sbyte up, uint buttons, int yaw)
        {
            PmoveCmd c = new PmoveCmd();
            c.Forward = fwd; c.Right = right; c.Up = up;
            c.Buttons = buttons; c.Yaw = yaw; c.ServerTimeMs = 0;
            return c;
        }

        private static PmoveState NewPs()
        {
            PmoveState ps = new PmoveState();
            ps.PmType = PmTypes.Player;
            ps.SpeedInt = 190;
            ps.GravityInt = 800;
            ps.Origin = new PmVec(0f, 0f, 0f);
            return ps;
        }

        internal static void SectionPmove()
        {
            PmoveTuning tune = PmoveTuning.Default;

            // ---------- A. wishspeed 公式（0x414DE0） ----------
            Try("A: wishspeed 归一化", delegate ()
            {
                PmoveState ps = NewPs();
                PmoveCmd straight = Cmd(127, 0, 0, 0, 0);
                float w1 = Pmove.GetWishSpeed(ps, ref straight, tune);
                Check(Math.Abs(w1 - 190f) < 0.01f, "A1: 满推 fwd=127 → wishspeed = ps->speed", "w=" + w1);

                PmoveCmd diag = Cmd(127, 127, 0, 0, 0);
                float w2 = Pmove.GetWishSpeed(ps, ref diag, tune);
                Check(Math.Abs(w2 - 190f) < 0.05f,
                    "A2: 斜向满杆 (127,127) 目标速度仍是 190（127 只是摇杆量程，方向不受影响）", "w=" + w2);

                PmoveCmd idle = Cmd(0, 0, 0, 0, 0);
                Check(Pmove.GetWishSpeed(ps, ref idle, tune) == 0f, "A3: 摇杆中立 → 0（反解的中立早退）", null);

                PmoveCmd fwdHalf = Cmd(64, 0, 0, 0, 0);
                float w3 = Pmove.GetWishSpeed(ps, ref fwdHalf, tune);
                Check(Math.Abs(w3 - 190f * 64f / 127f) < 0.05f,
                    "A4: 半杆 fwd=64 → 目标速度 190×64/127≈95.7（模拟量线性）", "w=" + w3);

                PmoveState spec = NewPs();
                spec.PmType = PmTypes.Spectator;
                float w4 = Pmove.GetWishSpeed(spec, ref straight, tune);
                Check(Math.Abs(w4 - 190f * 3f) < 0.01f, "A5: 观察者 pm_type=2 → ×3（0xDE7BC8）", "w=" + w4);
            });

            // ---------- B. 加速（0x414AD0） ----------
            Try("B: accelerate 收敛且不超调", delegate ()
            {
                PmoveState ps = NewPs();
                PmVec dir = new PmVec(1f, 0f, 0f);
                float maxSeen = 0f;
                for (int i = 0; i < 6; i++)
                {
                    Pmove.Accelerate(ps, dir, 190f, tune.Accelerate, 0.066f, tune);
                    if (ps.Velocity.X > maxSeen) maxSeen = ps.Velocity.X;
                }
                Check(ps.Velocity.X > 189.9f && ps.Velocity.X < 190.1f,
                    "B1: 多帧后到达 wishspeed", "vx=" + ps.Velocity.X);
                Check(maxSeen <= 190f + PmEps, "B2: 从不越过 wishspeed（addspeed 截断）", "max=" + maxSeen);

                PmoveState frozen = NewPs();
                frozen.PmFlags = PmFlags.Frozen;
                Pmove.Accelerate(frozen, dir, 190f, tune.Accelerate, 0.066f, tune);
                Check(frozen.Velocity.X == 0f, "B3: pm_flags&8 冻结 → 不加速（0x414AD0 首行）", null);
            });

            // ---------- C. 摩擦（0x414820） ----------
            Try("C: 摩擦衰减", delegate ()
            {
                PmoveState ps = NewPs();
                ps.GroundEntityNum = 0;
                ps.Velocity = new PmVec(190f, 0f, 0f);
                float v0 = ps.Velocity.X;
                Pmove.Friction(ps, 0.066f, tune);
                float v1 = ps.Velocity.X;
                Pmove.Friction(ps, 0.066f, tune);
                float v2 = ps.Velocity.X;
                Check(v1 < v0 && v2 < v1 && v2 > 0f,
                    "C1: 地面摩擦逐帧单调衰减", "v=" + v0 + "->" + v1 + "->" + v2);

                for (int i = 0; i < 20; i++) Pmove.Friction(ps, 0.066f, tune);
                Check(ps.Velocity.X == 0f, "C1b: 持续摩擦最终归零", "vx=" + ps.Velocity.X);

                PmoveState slow = NewPs();
                slow.Velocity = new PmVec(0.5f, 0.2f, 0f);
                Pmove.Friction(slow, 0.066f, tune);
                Check(slow.Velocity.X == 0f && slow.Velocity.Y == 0f,
                    "C2: speed < 1 → 速度归零（反解同一门槛）", null);

                PmoveState air = NewPs();
                air.PmType = PmTypes.Prone;       // 5.0 项只对 pm_type==5
                air.GroundEntityNum = 0x7FF;
                air.Velocity = new PmVec(190f, 0f, 0f);
                Pmove.Friction(air, 0.066f, tune);
                // [RE] 0x414A0C：pm_type==5 的 `drop += speed*5.0*dt` 不受"是否贴地"限制；
                // 空中没有 5.5 的地面项，只剩 5.0 这一项。
                float airExpect = 190f - 190f * 5f * 0.066f;
                Check(Math.Abs(air.Velocity.X - airExpect) < 0.05f,
                    "C3: 空中只有 pm_type==5 的 5.0*dt 衰减（0x414A0C）",
                    "vx=" + air.Velocity.X + " expect=" + airExpect);

                PmoveState normal = NewPs();      // PmType = Normal(0)
                normal.GroundEntityNum = 0x7FF;
                normal.Velocity = new PmVec(190f, 0f, 0f);
                Pmove.Friction(normal, 0.066f, tune);
                Check(Math.Abs(normal.Velocity.X - 190f) < 0.05f,
                    "C4: pm_type=0（默认分支）空中没有 5.0 项",
                    "vx=" + normal.Velocity.X);
            });

            // ---------- D. 跳跃 / 重力 / 落地 ----------
            Try("D: 跳跃、重力与落地", delegate ()
            {
                GroundPlaneWorld world = new GroundPlaneWorld(0f);
                PmoveState ps = NewPs();
                ps.GroundEntityNum = 0;      // 站在 z=0
                PmoveCmd jump = Cmd(0, 0, 127, 0x400, 0);

                Pmove.SingleStep(ps, ref jump, world, tune);
                Check(ps.Velocity.Z > 0f && ps.Origin.Z > 0f && !ps.OnGround,
                    "D1: 起跳 → 竖直速度为正、离地", "z=" + ps.Origin.Z + " vz=" + ps.Velocity.Z);

                // 空中重力递减
                float vz1 = ps.Velocity.Z;
                PmoveCmd air = Cmd(0, 0, 0, 0, 0);
                Pmove.SingleStep(ps, ref air, world, tune);
                Check(ps.Velocity.Z < vz1, "D2: 空中重力生效（pm_flags&0x800 未置）", "vz=" + ps.Velocity.Z);

                // 继续飞直到落地
                bool landed = false;
                for (int i = 0; i < 200 && !landed; i++)
                {
                    Pmove.SingleStep(ps, ref air, world, tune);
                    if (ps.OnGround) landed = true;
                }
                Check(landed && Math.Abs(ps.Origin.Z) < 0.25f,
                    "D3: 最终落回地面（z≈0，GroundEntityNum != 0x7FF）", "z=" + ps.Origin.Z);

                PmoveState nograv = NewPs();
                nograv.GroundEntityNum = 0x7FF;
                nograv.PmFlags = PmFlags.NoGravity;
                nograv.Velocity = new PmVec(0f, 0f, 0f);
                PmoveCmd idle2 = Cmd(0, 0, 0, 0, 0);
                Pmove.SingleStep(nograv, ref idle2, world, tune);
                Check(nograv.Velocity.Z == 0f && nograv.Origin.Z == 0f,
                    "D4: pm_flags&0x800 → 跳过重力（0x420950 判据）", null);

                // [RE] 0x40C5AF：vz = sqrt(2*g*H)，H=39（0xDE88B0）。
                // 起跳后同一帧会先被 AirMove 摩擦（5.0 项）再进入重力，所以这里校验公式值本身，
                // 以及"起跳确实给了向上的初速"。
                float expectJump = Pmove.JumpVelocityFor(800f, tune);
                Check(Math.Abs(expectJump - 249.8f) < 0.3f,
                    "D5: 跳速公式 sqrt(2·g·39) ≈ 249.8（g=800）", "v=" + expectJump);
                PmoveState jf = NewPs();
                jf.GroundEntityNum = 0;
                PmoveCmd jc = Cmd(0, 0, 127, 0x400, 0);
                Pmove.SingleStep(jf, ref jc, world, tune);
                Check(jf.Velocity.Z > 100f && jf.Velocity.Z <= expectJump + 0.1f,
                    "D6: 起跳帧竖直速度为正（摩擦后仍 >100）", "vz=" + jf.Velocity.Z);
                Check(jf.JumpTimeMs == tune.JumpCooldownMs,
                    "D7: 起跳后进入 500ms 冷却（0x40C810）", "t=" + jf.JumpTimeMs);

                // 按住不放不应重复起跳（边沿触发）
                float vzBefore = jf.Velocity.Z;
                Pmove.SingleStep(jf, ref jc, world, tune);
                Check(jf.Velocity.Z < vzBefore, "D8: 按住跳键不再给初速（上升沿判据）", "vz=" + jf.Velocity.Z);
            });

            // ---------- E. 瞄准移动减速位（0x41B000 → pm_flags&0x40，0x414DE0 ×0.4） ----------
            Try("E: ADS 减速位判据链", delegate ()
            {
                PmoveState ps = NewPs();
                ps.PmFlags |= PmFlags.AimDownSights;    // [RE] 0x41B000 要求 flags&0x10
                PmoveCmd fwd = Cmd(127, 0, 0, 0x800, 0);   // [RE] 0x41B014 要求 cmd.buttons&0x800
                Pmove.UpdateSprint(ps, ref fwd);
                Check((ps.PmFlags & PmFlags.AdsMoveSlow) != 0, "E1: ADS + 无阻断 → 0x40 置位", null);

                PmoveState blocked = NewPs();
                blocked.PmFlags |= PmFlags.AimDownSights;
                blocked.StatusBits = 0x400;      // ps+0x104 & 0xC00
                Pmove.UpdateSprint(blocked, ref fwd);
                Check((blocked.PmFlags & PmFlags.AdsMoveSlow) == 0, "E2: status&0xC00 → 禁止置位", null);

                PmoveState switching = NewPs();
                switching.PmFlags |= PmFlags.AimDownSights;
                switching.WeaponState = 10;      // 反解黑名单 {8,9,10,11,12}
                Pmove.UpdateSprint(switching, ref fwd);
                Check((switching.PmFlags & PmFlags.AdsMoveSlow) == 0, "E3: weaponState=10 → 禁止置位", null);

                PmoveState noAds = NewPs();
                Pmove.UpdateSprint(noAds, ref fwd);
                Check((noAds.PmFlags & PmFlags.AdsMoveSlow) == 0, "E4: 无 ADS 位 → 不置位（该位不是冲刺）", null);

                PmoveState slowPs = NewPs();
                slowPs.PmFlags |= PmFlags.AdsMoveSlow;
                float wsSlow = Pmove.GetWishSpeed(slowPs, ref fwd, tune);
                PmoveState fastPs = NewPs();
                float wsFast = Pmove.GetWishSpeed(fastPs, ref fwd, tune);
                Check(Math.Abs(wsSlow - wsFast * 0.4f) < 0.01f,
                    "E5: 置位时 wishspeed ×0.4（0xDE7F80）", "slow=" + wsSlow + " fast=" + wsFast);

                PmoveTuning noSlow = PmoveTuning.Default;
                noSlow.SlowFlagAffectsSpeed = false;
                Check(Math.Abs(Pmove.GetWishSpeed(slowPs, ref fwd, noSlow) - wsFast) < 0.01f,
                    "E6: 关掉开关后不再减速（证明是这条分支在起作用）", null);
            });

            // ---------- F. 事件环（ps+0x108 / 0x10C） ----------
            Try("F: 事件环 4 槽", delegate ()
            {
                PmoveState ps = NewPs();
                for (int i = 0; i < 6; i++) ps.EmitEvent(0x24, 1000 + i);
                Check(ps.EventSeq == 6, "F1: 序号每次 +1（&0xFF）", "seq=" + ps.EventSeq);
                Check(ps.EventType[0] == 0x24 && ps.EventType[2] == 0x24, "F2: 4 槽轮转覆盖", null);
                Check(ps.EventParm[0] == 1004 && ps.EventParm[1] == 1005,
                    "F3: 槽 0 是第 5 条、槽 1 是第 6 条（seq&3）", "p0=" + ps.EventParm[0] + " p1=" + ps.EventParm[1]);
            });

            // ---------- G. ADS 比例（0x422A90） ----------
            Try("G: ADS 比例加减与夹取", delegate ()
            {
                PmoveState ps = NewPs();
                ps.PmFlags |= PmFlags.AimDownSights;
                Pmove.UpdateAdsFraction(ps, tune, 0.066f);
                Pmove.UpdateAdsFraction(ps, tune, 0.066f);
                Check(ps.AdsFraction > 0f && ps.AdsFraction < 1f,
                    "G1: pm_flags&0x10 → 比例上升（尚未到顶）", "ads=" + ps.AdsFraction);

                for (int i = 0; i < 40; i++) Pmove.UpdateAdsFraction(ps, tune, 0.066f);
                Check(ps.AdsFraction == 1f, "G2: 上限夹到 1", "ads=" + ps.AdsFraction);

                ps.PmFlags &= ~PmFlags.AimDownSights;
                for (int i = 0; i < 40; i++) Pmove.UpdateAdsFraction(ps, tune, 0.066f);
                Check(ps.AdsFraction == 0f, "G3: 清位 → 回落到 0", "ads=" + ps.AdsFraction);
            });

            // ---------- H. 确定性（同输入同输出） ----------
            Try("H: 确定性", delegate ()
            {
                GroundPlaneWorld world = new GroundPlaneWorld(0f);
                PmoveState a = NewPs(); a.GroundEntityNum = 0;
                PmoveState b = NewPs(); b.GroundEntityNum = 0;
                PmoveCmd ca = Cmd(127, 64, 0, 0, 12345);
                PmoveCmd cb = ca;
                for (int i = 0; i < 30; i++)
                {
                    Pmove.SingleStep(a, ref ca, world, tune);
                    Pmove.SingleStep(b, ref cb, world, tune);
                }
                bool same = a.Origin.X == b.Origin.X && a.Origin.Y == b.Origin.Y && a.Origin.Z == b.Origin.Z
                            && a.Velocity.X == b.Velocity.X && a.EventSeq == b.EventSeq;
                Check(same, "H1: 相同输入序列 → 逐位相同的状态", "a=" + a.Origin + " b=" + b.Origin);
                Check(a.Origin.X != 0f || a.Origin.Y != 0f, "H2: 序列确实产生了位移（非空跑）", "a=" + a.Origin);
            });

            // ---------- I. pm_type 分派 ----------
            Try("I: pm_type 分派", delegate ()
            {
                GroundPlaneWorld world = new GroundPlaneWorld(0f);
                PmoveState dead = NewPs();
                dead.PmType = PmTypes.Dead;
                dead.Velocity = new PmVec(100f, 0f, 0f);
                PmoveCmd c = Cmd(127, 0, 0, 0, 0);
                Pmove.SingleStep(dead, ref c, world, tune);
                Check(dead.Velocity.X == 0f, "I1: pm_type=1 清速度（0x41D1C7）", "vx=" + dead.Velocity.X);

                PmoveState obs = NewPs();
                obs.PmType = PmTypes.Spectator;
                obs.Velocity = new PmVec(0f, 0f, 0f);
                PmoveCmd oc = Cmd(127, 0, 0, 0, 0);
                for (int i = 0; i < 8; i++) Pmove.SingleStep(obs, ref oc, world, tune);
                Check(obs.Origin.X > 0f, "I2: 观察者可以移动（×3）", "x=" + obs.Origin.X);
            });

            // ---------- J. 接入 GameWorld（movement_model=pmove） ----------
            Try("J: 接入权威世界（pmove 模型）", delegate ()
            {
                ServerConfig cfg = MoveCfg();
                cfg.MovementModel = "pmove";
                GameWorld w = new GameWorld(cfg, QuietLog());
                PlayerState p = w.Spawn(0);
                double z0 = p.Z;

                p.Move = 1; p.Yaw = 0;
                for (int i = 0; i < 20; i++) w.Frame(1.0 / 128.0);
                Check(p.X > 1.0, "J1: pmove 模型下前进产生位移", "x=" + p.X.ToString("0.000"));
                Check(p.OnGround && Math.Abs(p.Z - z0) < 0.05,
                    "J2: 水平移动保持贴地（trace 判地面）", "z=" + p.Z.ToString("0.000"));

                double vAfter = p.VX;
                p.Move = 0;
                w.Frame(1.0 / 128.0);
                Check(p.VX > 0 && p.VX < vAfter,
                    "J3: 停输入后仍有惯性（摩擦衰减，不是瞬时归零）",
                    "v_after=" + vAfter.ToString("0.00") + " v1=" + p.VX.ToString("0.00"));
            });

            // ---------- K. 近似碰撞世界（BoxPmoveWorld） ----------
            Try("K: 盒子碰撞世界", delegate ()
            {
                string json = "{\"ground_z\":0,\"world_bounds\":[-100,100,-100,100,-10,100],"
                            + "\"clips\":[{\"mid\":[100,0,0],\"half\":[10,1000,100],\"name\":\"wall\"}]}";
                BoxPmoveWorld world = BoxPmoveWorld.LoadFromText(json, "inline");
                Check(Math.Abs(world.GroundZ) < 0.001f && world.Boxes.Count == 1,
                    "K1: JSON 解析 ground_z / clips", "boxes=" + world.Boxes.Count);

                PmoveState ps = NewPs();
                ps.GroundEntityNum = 0;
                PmoveCmd c = Cmd(127, 0, 0, 0, 0);
                for (int i = 0; i < 200; i++) Pmove.SingleStep(ps, ref c, world, tune);

                // 墙的 x∈[90,110]，玩家 maxs.X=15 ⇒ 理论停点 x≈75
                Check(ps.Origin.X > 60f && ps.Origin.X < 76f,
                    "K2: 撞墙后停在墙前（Minkowski 扩张生效）", "x=" + ps.Origin.X);
                Check(Math.Abs(ps.Velocity.X) < 1f,
                    "K3: 法线方向速度被裁掉", "vx=" + ps.Velocity.X);
                Check(ps.OnGround && Math.Abs(ps.Origin.Z) < 0.01f,
                    "K4: 依然贴地（地面平面照常）", "z=" + ps.Origin.Z);

                // 斜着撞墙应该滑
                PmoveState slide = NewPs();
                slide.GroundEntityNum = 0;
                PmoveCmd d = Cmd(127, 127, 0, 0, 0);
                float contactMaxX = 0f;
                for (int i = 0; i < 200; i++)
                {
                    Pmove.SingleStep(slide, ref d, world, tune);
                    // 只在"还在墙的 y 跨度内"时统计：离开墙端（|y|>1000+玩家 15）后 x 当然可以继续增加
                    if (slide.Origin.Y > -1015f) contactMaxX = Math.Max(contactMaxX, slide.Origin.X);
                }
                Check(contactMaxX < 76f && slide.Origin.Y < -1f,
                    "K5: 斜撞墙沿墙滑动（贴墙期间 x 不越过 x≈75；离开墙端后才允许 x 增大）",
                    "x_contact=" + contactMaxX.ToString("0.00") + " x=" + slide.Origin.X.ToString("0.00")
                    + " y=" + slide.Origin.Y.ToString("0.00"));
            });

            // ---------- L. 真实 clipmap（brush 平面） ----------
            Try("L: clipmap 平面 brush 碰撞", delegate ()
            {
                string json =
                    "{\"planes\":[{\"normal\":[1,0,0],\"dist\":110},{\"normal\":[-1,0,0],\"dist\":-90},"
                  + "{\"normal\":[0,1,0],\"dist\":1000},{\"normal\":[0,-1,0],\"dist\":1000}],"
                  + "\"sides\":[{\"plane\":0},{\"plane\":1},{\"plane\":2},{\"plane\":3}],"
                  + "\"brushes\":[{\"numsides\":4,\"side_first\":0,\"contents\":134283264,"
                  + "\"bounds\":{\"mid\":[100,0,0],\"half\":[10,1000,50]}},"
                  + "{\"numsides\":0,\"side_first\":null,\"contents\":134283264,"
                  + "\"bounds\":{\"mid\":[0,200,0],\"half\":[20,20,20]}}],"
                  + "\"script_brushmodels\":[]}";
                ClipmapPmoveWorld w = ClipmapPmoveWorld.LoadFromText(json, "inline");
                w.GroundZ = 0f; w.HasGround = true;

                Check(w.PlaneBrushCount == 1 && w.BoxBrushCount == 1,
                    "L1: schema 识别（1 平面 brush + 1 盒子 brush）",
                    "plane=" + w.PlaneBrushCount + " box=" + w.BoxBrushCount);

                // 撞平面棱柱：x∈[90,110]，玩家 maxs.X=15 ⇒ 理论停点 75
                PmoveState ps = NewPs(); ps.GroundEntityNum = 0;
                PmoveCmd c = Cmd(127, 0, 0, 0, 0);
                for (int i = 0; i < 60; i++) Pmove.SingleStep(ps, ref c, w, tune);
                Check(ps.Origin.X > 60f && ps.Origin.X < 76f,
                    "L2: 被平面 brush 挡住（凸体扫掠）", "x=" + ps.Origin.X);
                Check(ps.OnGround && Math.Abs(ps.Origin.Z) < 0.01f,
                    "L3: 地面兜底生效", "z=" + ps.Origin.Z + " gnd=" + ps.OnGround);

                // 撞盒子 brush：y∈[180,220]，玩家 maxs.Y=15 ⇒ 理论停点 165
                PmoveState pb = NewPs(); pb.GroundEntityNum = 0;
                PmoveCmd cb = Cmd(0, -127, 0, 0, 0);   // yaw0: right=-Y ⇒ -Y 方向用 right=+127? 这里直接测 +Y
                cb.Right = -127;
                for (int i = 0; i < 60; i++) Pmove.SingleStep(pb, ref cb, w, tune);
                Check(pb.Origin.Y > 150f && pb.Origin.Y < 166f,
                    "L4: 被 AABB fallback brush 挡住", "y=" + pb.Origin.Y);

                // 起点在棱柱内部 → AllSolid
                PmoveState inside = NewPs();
                inside.Origin = new PmVec(100f, 0f, 0f);
                PmoveCmd ci = Cmd(0, 0, 0, 0, 0);
                Pmove.SingleStep(inside, ref ci, w, tune);
                Check(Math.Abs(inside.Velocity.X) < 0.001f && Math.Abs(inside.Velocity.Y) < 0.001f,
                    "L5: 起点在实心内 → 速度清零（AllSolid 路径）", "v=" + inside.Velocity);
            });

            // ---------- M. 真实 coop_train clipmap 文件（存在才测） ----------
            Try("M: 真实 clipmap 文件", delegate ()
            {
                string path = FindUp("config\\maps\\coop_train_clipmap.json");
                if (path == null)
                {
                    Console.WriteLine("  [skip] M: 未找到 config/maps/coop_train_clipmap.json（从 build/bin 起向上找）");
                    return;
                }
                ClipmapPmoveWorld w = ClipmapPmoveWorld.Load(path);
                // 这份 clipmap 只有 clip 体积（无地面），自测把地面放在 clip 盒子的高度上，
                // 否则玩家会在几帧内落到盒子下方、从底下穿过去（那是正确的物理，只是本测试不想要）。
                w.GroundZ = -57f;
                w.HasGround = true;
                Check(w.PlaneBrushCount >= 8 && w.BoxBrushCount >= 20,
                    "M1: 真实 clipmap 载入（≥8 平面 brush + ≥20 盒子 brush）",
                    "plane=" + w.PlaneBrushCount + " box=" + w.BoxBrushCount);

                // brush 21 是 4 平面棱柱（包围盒半长 33/40/105），原点附近应视为实心
                PmoveState ps = NewPs();
                ps.Origin = new PmVec(0f, 0f, 10f);
                PmoveCmd c = Cmd(0, 0, 0, 0, 0);
                Pmove.SingleStep(ps, ref c, w, tune);
                Check(Math.Abs(ps.Velocity.X) < 0.001f && Math.Abs(ps.Velocity.Y) < 0.001f,
                    "M2: 原点落在 brush21 棱柱内 → AllSolid 清零速度", "v=" + ps.Velocity);

                // brush 1（clip_player）世界中心 (-824,-96,-57)，半长 (8,80,48)：从外面撞它应被挡
                PmoveState pl = NewPs();
                pl.Origin = new PmVec(-824f, -500f, -57f);
                PmoveCmd cl = Cmd(0, 0, 0, 0, 0);
                cl.Right = -127;                       // yaw0: right=-Y ⇒ 这里得到 +Y
                for (int i = 0; i < 120; i++) Pmove.SingleStep(pl, ref cl, w, tune);
                Check(pl.Origin.Y < -176f && pl.Origin.Y > -260f,
                    "M3: 撞到 clip_player（y 半长 80 + 玩家 15 ⇒ 停在 y≈-191）", "y=" + pl.Origin.Y);
            });

            // ---------- N. 上台阶（0x421220 PM_StepSlideMove） ----------
            Try("N: 上台阶", delegate ()
            {
                // 12 高台阶（低于 StepSize=18）：应该爬上去
                BoxPmoveWorld low = new BoxPmoveWorld();
                low.GroundZ = 0f;
                low.AddBox(new PmVec(100f, 0f, 6f), new PmVec(20f, 1000f, 6f), "step12");

                PmoveState ps = NewPs(); ps.GroundEntityNum = 0;
                PmoveCmd c = Cmd(127, 0, 0, 0, 0);
                float peak = 0f;
                for (int i = 0; i < 16; i++)
                {
                    Pmove.SingleStep(ps, ref c, low, tune);
                    if (ps.Origin.Z > peak) peak = ps.Origin.Z;
                }
                Check(peak > 11.5f && peak < 12.5f,
                    "N1: 12 高台阶被爬上（peak z≈12）", "peak=" + peak + " x=" + ps.Origin.X);

                // 60 高的墙（远高于 StepSize）：必须挡住
                BoxPmoveWorld tall = new BoxPmoveWorld();
                tall.GroundZ = 0f;
                tall.AddBox(new PmVec(100f, 0f, 30f), new PmVec(20f, 1000f, 30f), "wall60");
                PmoveState pw = NewPs(); pw.GroundEntityNum = 0;
                PmoveCmd cw = Cmd(127, 0, 0, 0, 0);
                float peakW = 0f;
                for (int i = 0; i < 20; i++)
                {
                    Pmove.SingleStep(pw, ref cw, tall, tune);
                    if (pw.Origin.Z > peakW) peakW = pw.Origin.Z;
                }
                Check(peakW < 1f && pw.Origin.X < 70f,
                    "N2: 60 高的墙挡住（不爬、停在 x≈65）", "peak=" + peakW + " x=" + pw.Origin.X);

                // 平地不该被"抬"起来
                BoxPmoveWorld flat = new BoxPmoveWorld();
                flat.GroundZ = 0f;
                PmoveState pf = NewPs(); pf.GroundEntityNum = 0;
                PmoveCmd cf = Cmd(127, 0, 0, 0, 0);
                float peakF = 0f;
                for (int i = 0; i < 16; i++)
                {
                    Pmove.SingleStep(pf, ref cf, flat, tune);
                    if (pf.Origin.Z > peakF) peakF = pf.Origin.Z;
                }
                Check(peakF < 0.1f, "N3: 平地不触发上台阶", "peak=" + peakF);

                // 关掉开关 ⇒ 12 高台阶也上不去（证明是这条分支在起作用）
                PmoveTuning noStep = PmoveTuning.Default;
                noStep.EnableStepUp = false;
                PmoveState pn = NewPs(); pn.GroundEntityNum = 0;
                PmoveCmd cn = Cmd(127, 0, 0, 0, 0);
                float peakN = 0f;
                for (int i = 0; i < 16; i++)
                {
                    Pmove.SingleStep(pn, ref cn, low, noStep);
                    if (pn.Origin.Z > peakN) peakN = pn.Origin.Z;
                }
                Check(peakN < 1f && pn.Origin.X < 70f,
                    "N4: EnableStepUp=false ⇒ 同一台阶上不去（对照）", "peak=" + peakN + " x=" + pn.Origin.X);
            });

            // ---------- O. 碰撞节点树（BVH）等价性与加速 ----------
            Try("O: 碰撞节点树", delegate ()
            {
                Lcg rng = new Lcg(0x12345678u);
                ClipmapPmoveWorld w = new ClipmapPmoveWorld();
                w.HasGround = false;
                for (int i = 0; i < 200; i++)
                {
                    float cx = rng.F(-800f, 800f), cy = rng.F(-800f, 800f), cz = rng.F(0f, 200f);
                    float hx = rng.F(10f, 60f), hy = rng.F(10f, 60f), hz = rng.F(10f, 60f);
                    w.AddBox(new PmVec(cx, cy, cz), new PmVec(hx, hy, hz));
                }
                w.EnsureTree();
                Check(w.TreeBrushes == 200 && w.TreeNodes > 0,
                    "O1: 树已建立（200 brush）", "nodes=" + w.TreeNodes + " brushes=" + w.TreeBrushes);

                int mismatches = 0, hits = 0, traces = 2000;
                long treeVisits = 0;
                for (int i = 0; i < traces; i++)
                {
                    PmVec s = new PmVec(rng.F(-900f, 900f), rng.F(-900f, 900f), rng.F(-20f, 300f));
                    PmVec d = new PmVec(rng.F(-200f, 200f), rng.F(-200f, 200f), rng.F(-200f, 200f));
                    PmVec e = s + d;
                    PmTrace a, b;
                    w.DisableTree = true;
                    w.Trace(s, e, tune.Mins, tune.Maxs, out a);
                    w.DisableTree = false;
                    w.Trace(s, e, tune.Mins, tune.Maxs, out b);
                    treeVisits += w.LastTraceBrushVisits;
                    if (a.StartSolid != b.StartSolid) { mismatches++; continue; }
                    bool hitA = a.Fraction < 1f, hitB = b.Fraction < 1f;
                    if (hitA != hitB) { mismatches++; continue; }
                    if (hitA)
                    {
                        hits++;
                        float df = Math.Abs(a.Fraction - b.Fraction);
                        if (df > 1e-4f) mismatches++;
                        else if (df > 1e-6f && a.EntityNum != b.EntityNum) mismatches++;  // 同 fraction 的并列不比较实体
                    }
                }
                Check(mismatches == 0, "O2: 2000 条随机射线，树 == 全量遍历",
                    "mismatch=" + mismatches + " hits=" + hits);
                double avg = (double)treeVisits / traces;
                Console.WriteLine("       tree nodes=" + w.TreeNodes + " brushes=" + w.TreeBrushes +
                                  " avgBrushVisits=" + avg.ToString("0.0") + "/200" +
                                  " hits=" + hits + "/" + traces);
                Check(avg < 200 * 0.5, "O3: 平均访问 brush 数显著低于全量",
                    "avg=" + avg.ToString("0.0") + "/200");

                string path = FindUp("config\\maps\\coop_train_clipmap.json");
                if (path != null)
                {
                    ClipmapPmoveWorld cm = ClipmapPmoveWorld.Load(path);
                    cm.EnsureTree();
                    Check(cm.TreeBrushes == cm.Brushes.Count && cm.TreeNodes > 0,
                        "O4: 真实 clipmap 建树", "nodes=" + cm.TreeNodes + " brushes=" + cm.TreeBrushes);
                }
            });

            // ---------- P. contents 过滤 ----------
            Try("P: contents 过滤", delegate ()
            {
                Check(ClipContents.PlayerSolid == 0x02814011,
                    "P1: 玩家 mask = 客户端 push 实参 0x02814011", null);

                int m;
                bool parsed = ClipContents.TryParse("player", out m) && m == ClipContents.PlayerSolid
                           && ClipContents.TryParse("all", out m) && m == ClipContents.All
                           && ClipContents.TryParse("0x02814011", out m) && m == ClipContents.PlayerSolid
                           && ClipContents.TryParse("solid|playerclip", out m) && m == ClipContents.PlayerSolid;
                Check(parsed, "P2: mask 文本解析（player/all/0x/solid|playerclip）", null);

                PmVec s = new PmVec(0f, 0f, 0f);
                PmVec e = new PmVec(200f, 0f, 0f);
                PmTrace tr;

                // 只挡子弹的 brush（0x08028C0 形态：DETAIL|CLIPSHOT|MISSILECLIP|CANSHOTCLIP|SKY）
                int bulletOnlyContents = ClipContents.Detail | ClipContents.ClipShot
                                       | ClipContents.MissileClip | ClipContents.CanShotClip | ClipContents.Sky;
                ClipmapPmoveWorld bulletOnly = new ClipmapPmoveWorld();
                bulletOnly.AddBox(new PmVec(100f, 0f, 0f), new PmVec(10f, 10f, 10f), bulletOnlyContents);
                bulletOnly.Trace(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction >= 1f, "P3: 只挡子弹的 brush 不挡玩家（默认 player mask）", "frac=" + tr.Fraction);
                Check(bulletOnly.LastTraceContentsSkips >= 1,
                    "P4: 该 brush 确实被 contents 过滤掉了（不是没扫到）", "skips=" + bulletOnly.LastTraceContentsSkips);

                bulletOnly.ContentsMask = ClipContents.All;
                bulletOnly.Trace(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction < 1f, "P5: mask=all 时同一 brush 会挡（证明差别只来自过滤）", "frac=" + tr.Fraction);

                // 玩家 clip brush（0x08010000 形态）在"子弹 mask"下不挡；切回 player mask 才挡
                ClipmapPmoveWorld solidW = new ClipmapPmoveWorld();
                solidW.AddBox(new PmVec(100f, 0f, 0f), new PmVec(10f, 10f, 10f),
                              ClipContents.Detail | ClipContents.PlayerClip);
                solidW.ContentsMask = ClipContents.Bullet;
                solidW.Trace(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction >= 1f, "P6: 玩家 clip brush 在 bullet mask 下不挡", "frac=" + tr.Fraction);
                solidW.ContentsMask = ClipContents.PlayerSolid;
                solidW.Trace(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction < 1f, "P7: 切回 player mask 后挡（按 mask 而非按几何）", "frac=" + tr.Fraction);

                string path = FindUp("config\\maps\\coop_train_clipmap.json");
                if (path == null)
                {
                    Console.WriteLine("  [skip] P8/P9: 未找到 config/maps/coop_train_clipmap.json");
                    return;
                }

                ClipmapPmoveWorld cm = ClipmapPmoveWorld.Load(path);
                int blockPlayer = cm.BlockingBrushCount(ClipContents.PlayerSolid);
                int blockAll = cm.BlockingBrushCount(ClipContents.All);
                Check(blockPlayer == 28 && blockAll == cm.Brushes.Count && blockAll == 30,
                    "P8: 真实 clipmap 30 brush → 挡玩家 28 / 全挡 30",
                    "player=" + blockPlayer + " all=" + blockAll + " n=" + cm.Brushes.Count);

                string skippedNames = "";
                for (int i = 0; i < cm.Brushes.Count; i++)
                {
                    ClipBrush b = cm.Brushes[i];
                    if (ClipContents.Blocks(b.Contents, ClipContents.PlayerSolid)) continue;
                    if (skippedNames.Length > 0) skippedNames += ",";
                    skippedNames += (b.Name == null ? "#" + i : b.Name)
                                  + "(" + ClipContents.Name(b.Contents) + ")";
                }
                Check(skippedNames == "cqb_gate_clip(CANSHOTCLIP|MISSILECLIP|SKY|CLIPSHOT|DETAIL),me0_auto16(CANSHOTCLIP|MISSILECLIP|SKY|CLIPSHOT|DETAIL)",
                    "P9: 被过滤的正是 cqb_gate_clip / me0_auto16（只挡子弹的 brush）", skippedNames);

                // 随机射线：All 与 PlayerSolid 的结果差异，必须全部来自"不挡玩家的 brush"
                cm.EnsureTree();
                Lcg rng = new Lcg(0xC0FFEEu);
                int diffs = 0, badDiffs = 0, hitsAll = 0;
                // 随机射线很难撞到地图里那几个小 brush，改为"每条射线都朝某个 brush 的中心打"。
                for (int bi = 0; bi < cm.Brushes.Count; bi++)
                {
                    ClipBrush target = cm.Brushes[bi];
                    if (target.BoundsHalf.X <= 0f || target.BoundsHalf.Y <= 0f || target.BoundsHalf.Z <= 0f) continue;
                    PmVec c = target.BoundsMid + target.Origin;
                    for (int k = 0; k < 20; k++)
                    {
                        PmVec rs = c + new PmVec(rng.F(-300f, 300f), rng.F(-300f, 300f), rng.F(-300f, 300f));
                        PmVec re = c;
                        PmTrace a, b;
                        cm.ContentsMask = ClipContents.All;
                        cm.Trace(rs, re, tune.Mins, tune.Maxs, out a);
                        cm.ContentsMask = ClipContents.PlayerSolid;
                        cm.Trace(rs, re, tune.Mins, tune.Maxs, out b);
                        if (!(a.Fraction < 1f || a.StartSolid)) continue;
                        hitsAll++;
                        bool same = a.StartSolid == b.StartSolid && Math.Abs(a.Fraction - b.Fraction) < 1e-4f;
                        if (same) continue;
                        diffs++;
                        int ei = a.EntityNum;
                        if (ei < 0 || ei >= cm.Brushes.Count ||
                            ClipContents.Blocks(cm.Brushes[ei].Contents, ClipContents.PlayerSolid))
                            badDiffs++;
                    }
                }
                cm.ContentsMask = ClipContents.PlayerSolid;
                Check(badDiffs == 0 && diffs > 0,
                    "P10: 600 条打向各 brush 的射线，mask 差异全部来自被过滤的 brush",
                    "diffs=" + diffs + " bad=" + badDiffs + " hitsAll=" + hitsAll);
            });

            // ---------- Q. 子弹 trace / 点内容 / BVH refit ----------
            Try("Q: 子弹 trace、PointContents 与 BVH refit", delegate ()
            {
                PmVec s = new PmVec(0f, 0f, 0f);
                PmVec e = new PmVec(200f, 0f, 0f);
                PmTrace tr;

                // Q1/Q2：两种 clip 的"谁能挡谁"方向必须与 mask 一致
                ClipmapPmoveWorld playerClipW = new ClipmapPmoveWorld();
                playerClipW.AddBox(new PmVec(100f, 0f, 0f), new PmVec(10f, 10f, 10f),
                                   ClipContents.Detail | ClipContents.PlayerClip);
                playerClipW.Trace(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction < 1f, "Q1: playerclip 挡玩家", "frac=" + tr.Fraction);
                playerClipW.TraceShot(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction >= 1f, "Q2: playerclip **不挡子弹**（Bullet mask 无 PLAYERCLIP）", "frac=" + tr.Fraction);

                ClipmapPmoveWorld bulletClipW = new ClipmapPmoveWorld();
                bulletClipW.AddBox(new PmVec(100f, 0f, 0f), new PmVec(10f, 10f, 10f),
                                   ClipContents.Detail | ClipContents.ClipShot | ClipContents.MissileClip
                                   | ClipContents.CanShotClip | ClipContents.Sky);
                bulletClipW.Trace(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction >= 1f, "Q3: 只挡子弹的 clip 不挡玩家", "frac=" + tr.Fraction);
                bulletClipW.TraceShot(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction < 1f, "Q4: 同一 clip 挡子弹", "frac=" + tr.Fraction);

                // Q5/Q6：PointContents
                int pc = playerClipW.PointContents(new PmVec(100f, 0f, 0f), ClipContents.All);
                Check(pc == (ClipContents.Detail | ClipContents.PlayerClip),
                    "Q5: PointContents 返回原点所在 brush 的 contents", "contents=0x" + pc.ToString("X"));
                Check(playerClipW.PointContents(new PmVec(-100f, 0f, 0f), ClipContents.All) == 0,
                    "Q6: brush 外的点 → 0", null);
                Check((playerClipW.PointContents(new PmVec(100f, 0f, 0f), ClipContents.PlayerSolid) & ClipContents.PlayerClip) != 0,
                    "Q7: 带 mask 的 PointContents 与 mask 相交", null);

                // Q8/Q9/Q10：BVH refit（MoveBrush）
                ClipmapPmoveWorld mv = new ClipmapPmoveWorld();
                mv.AddBox(new PmVec(100f, 0f, 0f), new PmVec(10f, 10f, 50f));
                mv.AddBox(new PmVec(-300f, 0f, 0f), new PmVec(10f, 10f, 50f));
                mv.AddBox(new PmVec(0f, 300f, 0f), new PmVec(10f, 10f, 50f));
                mv.EnsureTree();
                int nodesBefore = mv.TreeNodes;
                mv.MoveBrush(0, new PmVec(100f, 0f, -100f));   // origin 偏移：中心从 (100,0,0) 挪到 (200,0,-100)
                Check(mv.TreeNodes == nodesBefore, "Q8: MoveBrush 不重建树（节点数不变）",
                    "nodes=" + mv.TreeNodes + "/" + nodesBefore);
                mv.Trace(new PmVec(0f, 0f, 0f), new PmVec(150f, 0f, 0f), tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction >= 1f, "Q9: 移走后原位置不再挡", "frac=" + tr.Fraction);
                mv.Trace(new PmVec(0f, 0f, -100f), new PmVec(190f, 0f, -100f), tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction < 1f, "Q10: 新位置开始挡", "frac=" + tr.Fraction);

                // Q11：refit 后树与全量遍历仍逐条一致
                Lcg rng = new Lcg(0xBEEF01u);
                int mismatch = 0;
                for (int i = 0; i < 200; i++)
                {
                    PmVec rs = new PmVec(rng.F(-500f, 500f), rng.F(-500f, 500f), rng.F(-200f, 200f));
                    PmVec re = rs + new PmVec(rng.F(-100f, 100f), rng.F(-100f, 100f), rng.F(-100f, 100f));
                    PmTrace a, b;
                    mv.DisableTree = true;
                    mv.Trace(rs, re, tune.Mins, tune.Maxs, out a);
                    mv.DisableTree = false;
                    mv.Trace(rs, re, tune.Mins, tune.Maxs, out b);
                    if (a.StartSolid != b.StartSolid) mismatch++;
                    else if (Math.Abs(a.Fraction - b.Fraction) > 1e-4f) mismatch++;
                }
                Check(mismatch == 0, "Q11: MoveBrush 后 200 条射线 树==全量", "mismatch=" + mismatch);

                // Q12/Q13：真实 clipmap 的点内容方向
                string path = FindUp("config\\maps\\coop_train_clipmap.json");
                if (path == null)
                {
                    Console.WriteLine("  [skip] Q12/Q13: 未找到 config/maps/coop_train_clipmap.json");
                    return;
                }
                ClipmapPmoveWorld cm = ClipmapPmoveWorld.Load(path);
                ClipBrush gate = null, clipPlayer = null;
                for (int i = 0; i < cm.Brushes.Count; i++)
                {
                    ClipBrush b = cm.Brushes[i];
                    if (b.Name == "cqb_gate_clip" && gate == null) gate = b;
                    if (b.Name == "clip_player" && clipPlayer == null) clipPlayer = b;
                }
                Check(gate != null && clipPlayer != null, "Q12: 找到 cqb_gate_clip / clip_player", null);
                PmVec gatePt = gate.BoundsMid + gate.Origin;
                PmVec clipPt = clipPlayer.BoundsMid + clipPlayer.Origin;
                int gpc = cm.PointContents(gatePt, ClipContents.All);
                int cpc = cm.PointContents(clipPt, ClipContents.All);
                Check((gpc & ClipContents.ClipShot) != 0 && (gpc & ClipContents.PlayerClip) == 0,
                    "Q13: cqb_gate_clip 点内容=挡子弹不挡玩家", "0x" + gpc.ToString("X"));
                Check((cpc & ClipContents.PlayerClip) != 0,
                    "Q14: clip_player 点内容含 PLAYERCLIP", "0x" + cpc.ToString("X"));
            });

            // ---------- R. Pmove 常数锁定（值都从镜像里读出，防止回归手滑） ----------
            Try("R: Pmove 常数与蹲伏台阶", delegate ()
            {
                PmoveTuning t = PmoveTuning.Default;
                Check(Math.Abs(t.Friction - 5.5f) < 1e-6f, "R1: 摩擦 5.5（0xDE87A0）", "f=" + t.Friction);
                Check(Math.Abs(t.StopSpeed - 100f) < 1e-6f, "R2: stopspeed 100（0xDBEE44）", null);
                Check(Math.Abs(t.Accelerate - 8f) < 1e-6f, "R3: 地面 accel 8（0xDADA68）", null);
                Check(Math.Abs(t.AirAccelerate - 1f) < 1e-6f, "R4: 空中 accel 1.0（0x4159A5 fld1）", null);
                Check(Math.Abs(t.AccelerateClamp - 100f) < 1e-6f, "R5: 加速截断 100（0xDE7C08）", null);
                Check(Math.Abs(t.StepSize - 18f) < 1e-6f && Math.Abs(t.DuckStepSize - 10f) < 1e-6f,
                    "R6: 台阶 18 / 蹲伏 10（0xDE81BC / 0xD599EC）", null);

                // 蹲伏（pm_flags&1）时只能爬 10：12 高台阶应当爬不上
                BoxPmoveWorld low = new BoxPmoveWorld();
                low.GroundZ = 0f;
                low.AddBox(new PmVec(100f, 0f, 6f), new PmVec(20f, 1000f, 6f), "step12");
                PmoveState duck = NewPs(); duck.GroundEntityNum = 0; duck.PmFlags = PmFlags.Duck;
                duck.GroundNormal = new PmVec(0f, 0f, 1f);
                PmoveCmd c = Cmd(127, 0, 0, 0, 0);
                float peak = 0f;
                for (int i = 0; i < 16; i++)
                {
                    Pmove.SingleStep(duck, ref c, low, t);
                    if (duck.Origin.Z > peak) peak = duck.Origin.Z;
                }
                Check(peak < 1f, "R7: 蹲伏时 12 高台阶爬不上（step=10）", "peak=" + peak);

                BoxPmoveWorld low8 = new BoxPmoveWorld();
                low8.GroundZ = 0f;
                low8.AddBox(new PmVec(100f, 0f, 4f), new PmVec(20f, 1000f, 4f), "step8");
                PmoveState duck2 = NewPs(); duck2.GroundEntityNum = 0; duck2.PmFlags = PmFlags.Duck;
                duck2.GroundNormal = new PmVec(0f, 0f, 1f);
                float peak8 = 0f;
                for (int i = 0; i < 16; i++)
                {
                    Pmove.SingleStep(duck2, ref c, low8, t);
                    if (duck2.Origin.Z > peak8) peak8 = duck2.Origin.Z;
                }
                Check(peak8 > 7.5f && peak8 < 8.5f, "R8: 蹲伏时 8 高台阶仍能上", "peak=" + peak8);
            });

            // ---------- S. 公式级修正（analysis/pmove_formulas.md） ----------
            Try("S: 加速下限 / 重力梯形 / 摩擦双项 / dmz 档位", delegate ()
            {
                // S1: 加速基数 = max(wishspeed,100)。wishspeed=10 时一帧增量应被 addspeed 截到 10，
                //     若用 min(wishspeed,100) 只会走 8*0.016*10=1.28。
                PmoveState low = NewPs();
                PmVec dir = new PmVec(1f, 0f, 0f);
                Pmove.Accelerate(low, dir, 10f, 8f, 0.016f, tune);
                Check(Math.Abs(low.Velocity.X - 10f) < 0.01f,
                    "S1: 加速基数用 max(wishspeed,100)（小 wishspeed 被 100 抬高）", "vx=" + low.Velocity.X);

                // S2: 重力梯形：vz = 0.5*(old + (old - g*dt))
                GroundPlaneWorld farGround = new GroundPlaneWorld(-10000f);
                PmoveState air = NewPs();
                air.GroundEntityNum = 0x7FF;
                air.Origin = new PmVec(0f, 0f, 100f);
                PmoveCmd idle = Cmd(0, 0, 0, 0, 0);
                Pmove.SingleStep(air, ref idle, farGround, tune);
                float dt = tune.MaxStepMs / 1000f;
                float expectVz = 0.5f * (0f + (0f - 800f * dt));
                Check(Math.Abs(air.Velocity.Z - expectVz) < 0.05f,
                    "S2: 重力梯形积分 vz=0.5*(old+new)（0x4209E6..0x4209F2）",
                    "vz=" + air.Velocity.Z + " expect=" + expectVz);

                // S3: 地面摩擦 = 5.5 + pm_type==5 的 5.0
                PmoveState gnd = NewPs();
                gnd.PmType = PmTypes.Prone;
                gnd.GroundEntityNum = 0;
                gnd.Velocity = new PmVec(190f, 0f, 0f);
                Pmove.Friction(gnd, 0.066f, tune);
                float expect = 190f - 190f * 10.5f * 0.066f;
                Check(Math.Abs(gnd.Velocity.X - expect) < 0.05f,
                    "S3: 地面摩擦两项（5.5×control + 5.0×speed，0x4149F8/0x414A14，仅 pm_type5）",
                    "vx=" + gnd.Velocity.X + " expect=" + expect);

                PmoveState gnd0 = NewPs();        // 正常玩家 = 0
                gnd0.GroundEntityNum = 0;
                gnd0.Velocity = new PmVec(190f, 0f, 0f);
                Pmove.Friction(gnd0, 0.066f, tune);
                float expect0 = 190f - 190f * 5.5f * 0.066f;
                Check(Math.Abs(gnd0.Velocity.X - expect0) < 0.05f,
                    "S3b: 正常玩家(PM_WalkMove) 只有 5.5 地面摩擦",
                    "vx=" + gnd0.Velocity.X + " expect=" + expect0);

                // S4: dmz/tdmz 档位
                Check(Math.Abs(Pmove.ApplyDmzScale(190f, 0x2u) - 285f) < 0.01f &&
                      Math.Abs(Pmove.ApplyDmzScale(190f, 0u) - 95f) < 0.01f &&
                      Math.Abs(Pmove.ApplyDmzScale(0f, 0u) - 0.75f) < 0.01f,
                    "S4: dmz 档位 buttons&2 → ×1.5 / 否则 ×0.5，ws==0 先取 1.5", null);
            });

            // ---------- T. 动态 brush 开关（对应引擎 0x43EA00 插入 / 0x43EB70 删除） ----------
            Try("T: SetBrushEnabled", delegate ()
            {
                ClipmapPmoveWorld w = new ClipmapPmoveWorld();
                w.AddBox(new PmVec(100f, 0f, 0f), new PmVec(10f, 10f, 10f));
                w.EnsureTree();
                int nodes = w.TreeNodes;
                PmVec s = new PmVec(0f, 0f, 0f), e = new PmVec(200f, 0f, 0f);
                PmTrace tr;

                w.Trace(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction < 1f, "T1: 启用时挡住", "frac=" + tr.Fraction);
                Check(w.BlockingBrushCount(ClipContents.PlayerSolid) == 1, "T2: 统计包含启用 brush", null);

                w.SetBrushEnabled(0, false);
                w.Trace(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction >= 1f, "T3: 关闭后不再挡", "frac=" + tr.Fraction);
                Check(w.PointContents(new PmVec(100f, 0f, 0f), ClipContents.All) == 0,
                    "T4: 关闭后点内容为 0", null);
                Check(w.BlockingBrushCount(ClipContents.PlayerSolid) == 0, "T5: 统计排除关闭 brush", null);
                Check(w.TreeNodes == nodes, "T6: 开关不重建树", "nodes=" + w.TreeNodes);

                w.SetBrushEnabled(0, true);
                w.Trace(s, e, tune.Mins, tune.Maxs, out tr);
                Check(tr.Fraction < 1f, "T7: 重新打开后又挡住", "frac=" + tr.Fraction);
            });

            // ---------- U. pm_type 分派（0x41D051 跳表，P0） ----------
            Try("U: pm_type 分派", delegate ()
            {
                GroundPlaneWorld world = new GroundPlaneWorld(0f);

                PmoveState normal = NewPs();
                // [PMTYPE 2026-11-18 定案] 0x41D047 `dec eax` ⇒ index = pm_type-1；
                // pm_type=0 走 `ja 0x41D2F3` 默认分支 → 地面移动 0x415B70。
                // 参考实现实测 pm_type=0 且玩家在动（REF_LOBBY_KIT run_20261017_1720.txt）。
                Check(normal.PmType == PmTypes.Normal && PmTypes.Normal == 0,
                    "U1: 正常玩家 = pm_type 0（默认分支 0x41D2F3 → 0x415B70）", "type=" + normal.PmType);

                PmoveState nomove = NewPs();
                nomove.PmType = PmTypes.PlayerAlt;      // 6 = 无移动
                nomove.Origin = new PmVec(0f, 0f, 10f);
                nomove.GroundEntityNum = 0;
                PmoveCmd fwd = Cmd(127, 0, 0, 0, 0);
                Pmove.SingleStep(nomove, ref fwd, world, tune, 0.066f);
                Check(Math.Abs(nomove.Origin.X) < 0.01f && Math.Abs(nomove.Origin.Y) < 0.01f,
                    "U2: pm_type 6 不移动", "origin=" + nomove.Origin.X + "," + nomove.Origin.Y);

                PmoveState dead = NewPs();
                dead.PmType = PmTypes.Dead;
                dead.Velocity = new PmVec(200f, 0f, 0f);
                PmoveCmd idle = Cmd(0, 0, 0, 0, 0);
                Pmove.SingleStep(dead, ref idle, world, tune, 0.066f);
                Check(dead.Velocity.X == 0f && dead.Velocity.Y == 0f,
                    "U3: dead 清速度", "v=" + dead.Velocity.X);

                PmoveState prone = NewPs();
                prone.PmType = PmTypes.Prone;
                prone.Origin = new PmVec(0f, 0f, 0f);
                prone.GroundEntityNum = 0;
                PmoveCmd fwd2 = Cmd(127, 0, 0, 0, 0);
                Pmove.SingleStep(prone, ref fwd2, world, tune, 0.066f);
                Check(prone.Origin.X > 0f,
                    "U4: pm_type 5 仍可移动（prone/特殊分支）", "x=" + prone.Origin.X);
            });

            // ---------- V. 细节层（P1/P2：子步/计时/跳跃时间戳/摩擦 0x100/ADS 速率） ----------
            Try("V: 细节层", delegate ()
            {
                GroundPlaneWorld world = new GroundPlaneWorld(0f);

                // pm_time 以 1/100 秒递增
                PmoveState ps = NewPs();
                ps.GroundEntityNum = 0; ps.GroundNormal = new PmVec(0f, 0f, 1f);
                PmoveCmd idle = Cmd(0, 0, 0, 0, 0);
                Pmove.SingleStep(ps, ref idle, world, tune, 0.05f);
                Check(ps.PmTime == 5, "V1: pm_time 按 1/100 秒递增", "pm_time=" + ps.PmTime);

                // pm_flags&0x100 跳过主摩擦
                PmoveState flag100 = NewPs();
                flag100.GroundEntityNum = 0; flag100.GroundNormal = new PmVec(0f, 0f, 1f);
                flag100.PmFlags = 0x100;
                flag100.Velocity = new PmVec(190f, 0f, 0f);
                Pmove.Friction(flag100, 0.05f, tune);
                Check(Math.Abs(flag100.Velocity.X - 190f) < 0.01f,
                    "V2: pm_flags&0x100 跳过主摩擦", "vx=" + flag100.Velocity.X);

                // 跳跃冷却改为 commandTime 时间戳
                PmoveState j1 = NewPs();
                j1.GroundEntityNum = 0; j1.GroundNormal = new PmVec(0f, 0f, 1f);
                j1.CommandTimeMs = 1000;
                PmoveCmd early = Cmd(0, 0, 0, 0x400, 0);
                early.ServerTimeMs = 1200;      // 200ms < 500ms
                Pmove.SingleStep(j1, ref early, world, tune, 0.05f);
                Check(j1.Velocity.Z <= 0f, "V3: commandTime 时间戳 <500ms 禁止起跳", "vz=" + j1.Velocity.Z);

                PmoveState j2 = NewPs();
                j2.GroundEntityNum = 0; j2.GroundNormal = new PmVec(0f, 0f, 1f);
                j2.CommandTimeMs = 1000;
                PmoveCmd late = Cmd(0, 0, 0, 0x400, 0);
                late.ServerTimeMs = 1600;       // 600ms >= 500ms
                Pmove.SingleStep(j2, ref late, world, tune, 0.05f);
                Check(j2.Velocity.Z > 0f, "V4: >=500ms 允许起跳", "vz=" + j2.Velocity.Z);

                // 子步循环：一包 132ms 应至少推进一个 66ms 子步并追平 commandTime
                PmoveState rs = NewPs();
                rs.GroundEntityNum = 0; rs.GroundNormal = new PmVec(0f, 0f, 1f);
                PmoveCmd rc = Cmd(127, 0, 0, 0, 0);
                rc.ServerTimeMs = 132;
                PmoveCmd[] one = { rc };
                Pmove.RunSequence(rs, one, world, tune);
                Check(rs.CommandTimeMs == 132 && rs.Origin.X > 5f,
                    "V5: RunSequence 子步追平 commandTime", "t=" + rs.CommandTimeMs + " x=" + rs.Origin.X);

                // ADS 每毫秒速率
                PmoveState ads = NewPs();
                ads.PmFlags |= PmFlags.AimDownSights;
                ads.AdsRateInPerMs = 0.002f;
                Pmove.UpdateAdsFraction(ads, tune, 0.05f);   // 50ms * 0.002 = 0.1
                Check(Math.Abs(ads.AdsFraction - 0.1f) < 1e-4f,
                    "V6: ADS 速率按每毫秒积分", "ads=" + ads.AdsFraction);
            });

            // ---------- W. 五步补全（0x41C9C0 / 0x41AA90 / 0x417D10 / 0x421DE0） ----------
            Try("W: 缺失步骤", delegate ()
            {
                // W1: 未蹲伏（pm_flags&1==0）→ 无条件清 0x200（0x41CB2A）
                PmoveState w1 = NewPs();
                w1.PmFlags = PmFlags.AimMoveLock | PmFlags.AimDownSights;
                PmoveCmd idle = Cmd(0, 0, 0, 0, 0);
                Pmove.UpdateCmdEdge(w1, ref idle);
                Check((w1.PmFlags & PmFlags.AimMoveLock) == 0 && (w1.PmFlags & PmFlags.AimDownSights) != 0,
                    "W1: 未蹲伏清 0x200（不动 0x10）", "f=0x" + w1.PmFlags.ToString("X"));

                // W2: 幅值变大 → changed，武器空闲 → 清 0x200 + 事件 0x18（清 0x10）
                PmoveState w2 = NewPs();
                w2.PmFlags = PmFlags.Duck | PmFlags.AimMoveLock | PmFlags.AimDownSights;
                w2.PrevForward = 0; w2.PrevRight = 0;
                PmoveCmd big = Cmd(127, 0, 0, 0, 0);
                Pmove.UpdateCmdEdge(w2, ref big);
                Check((w2.PmFlags & PmFlags.AimMoveLock) == 0 && (w2.PmFlags & PmFlags.AimDownSights) == 0,
                    "W2: |curF|>|oldF| → changed 清 0x200/0x10", "f=0x" + w2.PmFlags.ToString("X"));
                Check(w2.EventType[(w2.EventSeq - 1) & 3] == 0x18, "W2b: 发事件 0x18", "type=" + w2.EventType[(w2.EventSeq - 1) & 3]);

                // W3: 幅值变小 → steady；非 ADS 且武器空闲 → 清 0x200（0x41CACC）
                PmoveState w3 = NewPs();
                w3.PmFlags = PmFlags.Duck | PmFlags.AimMoveLock;
                w3.PrevForward = 127;
                PmoveCmd small = Cmd(64, 0, 0, 0, 0);
                Pmove.UpdateCmdEdge(w3, ref small);
                Check((w3.PmFlags & PmFlags.AimMoveLock) == 0,
                    "W3: |curF|<|oldF| 不算 changed，但 steady 仍清 0x200", "f=0x" + w3.PmFlags.ToString("X"));

                // W4: 视角钳制——pitch 20000 单位 = 109.9° → 85°
                PmoveState w4 = NewPs();
                PmoveCmd look = Cmd(0, 0, 0, 0, 0);
                look.Pitch = 20000;
                Pmove.UpdateViewAngles(w4, ref look);
                Check(Math.Abs(w4.ViewPitchDeg - 85f) < 0.01f,
                    "W4: pitch 钳到 +85（0xE6ADA4）", "pitch=" + w4.ViewPitchDeg);
                PmoveCmd lookDown = Cmd(0, 0, 0, 0, 0);
                lookDown.Pitch = 45000;                      // -112.8° → -85
                Pmove.UpdateViewAngles(w4, ref lookDown);
                Check(Math.Abs(w4.ViewPitchDeg + 85f) < 0.01f,
                    "W4b: pitch 钳到 -85", "pitch=" + w4.ViewPitchDeg);
                PmoveCmd yawWrap = Cmd(0, 0, 0, 0, 40000);   // 219.7° → -140.3°
                Pmove.UpdateViewAngles(w4, ref yawWrap);
                Check(Math.Abs(w4.ViewYawDeg + 140.27f) < 0.5f,
                    "W4c: yaw 归一化到 (-180,180]", "yaw=" + w4.ViewYawDeg);

                // W5: pm_type 5 强制盒（0,0,4)/(8,8,12)，清 flags&3，吃 buttons&0x100
                PmoveState w5 = NewPs();
                w5.PmType = PmTypes.Prone;
                w5.PmFlags = 3;
                w5.Stance = 0x16;
                PmoveCmd proneCmd = Cmd(0, 0, 0, 0x100, 0);
                Pmove.UpdatePlayerBounds(w5, ref proneCmd, tune);
                Check(w5.HasBounds && w5.BoundsMins.Z == 4f && w5.BoundsMaxs.X == 8f && w5.BoundsMaxs.Z == 12f,
                    "W5: prone 盒 (0,0,4)/(8,8,12)（0x417D44..74）", null);
                Check((w5.PmFlags & 3) == 0 && w5.Stance == 0 && w5.ViewZOffset == 0f,
                    "W5b: 清 flags&3 / Stance / ViewZOffset", "f=0x" + w5.PmFlags.ToString("X"));
                Check((proneCmd.Buttons & 0x100u) == 0 && w5.EventType[(w5.EventSeq - 1) & 3] == 0x0C,
                    "W5c: buttons&0x100 → 事件 0x0C", "buttons=0x" + proneCmd.Buttons.ToString("X"));

                // W6: 0x421DE0 —— 蹲伏 + 非瞄准武器 + ads=0 + 未持 ADS 起步 → 0x210
                PmoveState w6 = NewPs();
                w6.PmFlags = PmFlags.Duck;
                w6.PrevButtons = 0;
                PmoveCmd aim = Cmd(0, 0, 0, 0x800, 0);
                Pmove.UpdateWeaponFlags(w6, ref aim);
                Check((w6.PmFlags & 0x210) == 0x210,
                    "W6: 蹲伏静止起步 → 0x10|0x200（0x421FFE）", "f=0x" + w6.PmFlags.ToString("X"));

                // W6b: 站姿（无 0x1）→ 只置 0x10
                PmoveState w6b = NewPs();
                PmoveCmd aim2 = Cmd(0, 0, 0, 0x800, 0);
                Pmove.UpdateWeaponFlags(w6b, ref aim2);
                Check((w6b.PmFlags & 0x10) != 0 && (w6b.PmFlags & 0x200) == 0,
                    "W6b: 站姿 ADS → 只置 0x10", "f=0x" + w6b.PmFlags.ToString("X"));

                // W6c: bit25 强制取消 → 事件 0x18 + 清 0x10
                PmoveState w6c = NewPs();
                PmoveCmd cancel = Cmd(0, 0, 0, 0x2000000 | 0x800, 0);
                Pmove.UpdateWeaponFlags(w6c, ref cancel);
                Check((w6c.PmFlags & PmFlags.AimDownSights) == 0,
                    "W6c: bit25 取消 ADS", "f=0x" + w6c.PmFlags.ToString("X"));

                // W6d: 抬枪状态 1（canUse 黑名单）→ 不置 0x10
                PmoveState w6d = NewPs();
                w6d.WeaponState = 1;
                PmoveCmd aim3 = Cmd(0, 0, 0, 0x800, 0);
                Pmove.UpdateWeaponFlags(w6d, ref aim3);
                Check((w6d.PmFlags & PmFlags.AimDownSights) == 0,
                    "W6d: weaponState=1 canUse=0 → 不置 0x10", "f=0x" + w6d.PmFlags.ToString("X"));
            });

            // ---------- X. 愿望速度完整闭式（0x415080/0x4153B0/0x414F40） ----------
            Try("X: 愿望速度闭式", delegate ()
            {
                // X1: 右移轴权 0.8（0xDE8018）
                PmoveState x1 = NewPs();
                PmoveCmd right = Cmd(0, 127, 0, 0, 0);
                float w1 = Pmove.GetWishSpeed(x1, ref right, tune);
                Check(Math.Abs(w1 - 152f) < 0.01f, "X1: right×0.8 → 152", "w=" + w1);

                // X2: 后退轴权 0.7（0xDE8600）
                PmoveState x2 = NewPs();
                PmoveCmd back = Cmd(-127, 0, 0, 0, 0);
                float w2 = Pmove.GetWishSpeed(x2, ref back, tune);
                Check(Math.Abs(w2 - 133f) < 0.01f, "X2: 后退×0.7 → 133", "w=" + w2);

                // X3: fA(+0x908) 逐帧乘 ws（DETAIL 修正后的极性）
                PmoveState x3 = NewPs();
                x3.WeaponIndex = 1;
                x3.MoveScaleA = 0.9f;
                PmoveCmd fwd = Cmd(127, 0, 0, 0, 0);
                float w3 = Pmove.GetWishSpeed(x3, ref fwd, tune);
                Check(Math.Abs(w3 - 171f) < 0.01f, "X3: fA=0.9 → 171", "w=" + w3);

                // X4: slowGate（0x40）时 fA 不乘，但 ×0.4
                PmoveState x4 = NewPs();
                x4.WeaponIndex = 1;
                x4.MoveScaleA = 0.9f;
                x4.PmFlags = PmFlags.AdsMoveSlow;
                float w4 = Pmove.GetWishSpeed(x4, ref fwd, tune);
                Check(Math.Abs(w4 - 76f) < 0.01f, "X4: slowGate ×0.4 且跳过 fA → 76", "w=" + w4);

                // X5: fB(+0x90C) 恒乘
                PmoveState x5 = NewPs();
                x5.WeaponIndex = 1;
                x5.MoveScaleB = 2f;
                float w5 = Pmove.GetWishSpeed(x5, ref fwd, tune);
                Check(Math.Abs(w5 - 380f) < 0.01f, "X5: fB=2 → 380", "w=" + w5);

                // X6: 姿态因子（0x414F40）：11 → 0.15，40 → 0.65
                PmoveState x6 = NewPs(); x6.Stance = 11;
                Check(Math.Abs(Pmove.GetWishSpeed(x6, ref fwd, tune) - 28.5f) < 0.01f,
                    "X6: Stance=11 → ×0.15", null);
                x6.Stance = 40;
                Check(Math.Abs(Pmove.GetWishSpeed(x6, ref fwd, tune) - 123.5f) < 0.01f,
                    "X6b: Stance=40 → ×0.65", null);
                x6.Stance = 0x16;
                Check(Math.Abs(Pmove.GetWishSpeed(x6, ref fwd, tune) - 38f) < 0.01f,
                    "X6c: Stance=0x16 → ×0.2", null);

                // X7: pm_flags&0x4000 → ×1.5（0xDE7F10）
                PmoveState x7 = NewPs();
                x7.PmFlags = 0x4000;
                Check(Math.Abs(Pmove.GetWishSpeed(x7, ref fwd, tune) - 285f) < 0.01f,
                    "X7: 0x4000 → ×1.5", null);

                // X8: 姿态 accel 表与 1.0 覆写（0x415DA6..）
                PmoveState x8 = NewPs();
                Check(Math.Abs(Pmove.StanceAccel(x8) - 9f) < 0.001f, "X8: 默认 accel=9", null);
                x8.Stance = 40;
                Check(Math.Abs(Pmove.StanceAccel(x8) - 12f) < 0.001f, "X8b: 蹲姿 accel=12", null);
                x8.Stance = 11;
                Check(Math.Abs(Pmove.StanceAccel(x8) - 19f) < 0.001f, "X8c: 低姿 accel=19", null);
                x8.Stance = 0; x8.PmlFlags48 = 2;
                Check(Math.Abs(Pmove.StanceAccel(x8) - 1f) < 0.001f, "X8d: pml+0x48 bit1 → 1.0 覆写", null);
                x8.PmlFlags48 = 0; x8.PmFlags = 0x100;
                Check(Math.Abs(Pmove.StanceAccel(x8) - 1f) < 0.001f, "X8e: pm_flags&0x100 → 1.0 覆写", null);
                x8.PmFlags = 0x80;
                Check(Math.Abs(Pmove.StanceAccel(x8) - 2.25f) < 0.001f, "X8f: 0x80 → ×0.25", null);

                // X9: 部署武器判据（class 13 + fire 4..6 + ps+0x2A0>0）
                PmoveState x9 = NewPs();
                x9.WeaponIndex = 1;
                x9.WeaponClass = 0x0D; x9.FireType = 4; x9.DeployedTimer2A0 = 1;
                x9.MoveScaleA = 0.9f;
                float w9 = Pmove.GetWishSpeed(x9, ref fwd, tune);
                Check(Math.Abs(w9 - 76f) < 0.01f && Pmove.IsDeployedWeaponPred(x9),
                    "X9: 部署武器 slowGate ×0.4 且跳过 fA", "w=" + w9);

                // X10: 观察者 pm_type 3 → ×6
                PmoveState x10 = NewPs();
                x10.PmType = PmTypes.Intermission;
                Check(Math.Abs(Pmove.GetWishSpeed(x10, ref fwd, tune) - 1140f) < 0.01f,
                    "X10: pm_type 3 → ×6", null);

                // X11: 0x4153B0 静态恒等（没有 ms 时为 1.0；正 K 未补丁）
                Check(Math.Abs(Pmove.CalcSprintSpeedScale(0) - 1f) < 0.001f &&
                      Math.Abs(Pmove.CalcSprintSpeedScale(500) - 1f) < 0.001f,
                    "X11: 0x4153B0 静态恒 1.0", null);
            });

            // ---------- Y. 视角高度 0x423060（VIEWHEIGHT_CLOSURE §5/§10） ----------
            Try("Y: 视角高度", delegate ()
            {
                float dt = 1f / 128f;
                PmoveState y1 = NewPs();
                y1.GroundEntityNum = 0;
                y1.ViewHeightCur = 100f;
                y1.ViewH = new float[] { 6f, 5f, 4f, 10f, 8f, 7f, 4f, 0.6f, 0f, 5f, 1.05f, 1.1f };
                Pmove.UpdateStance(y1, tune, dt);
                Check(Math.Abs(y1.ViewHeightCur - 92.03125f) < 0.01f,
                    "Y1: 站姿 −base·dt·255 = 92.03125", "h=" + y1.ViewHeightCur);

                PmoveState y2 = NewPs();
                y2.GroundEntityNum = 0; y2.StatusBits = 0x4; y2.ViewHeightCur = 100f;
                y2.ViewH = y1.ViewH;
                Pmove.UpdateStance(y2, tune, dt);
                Check(Math.Abs(y2.ViewHeightCur - 91.6328125f) < 0.01f,
                    "Y2: 蹲姿(eFlags 0x4) ×w978=1.05", "h=" + y2.ViewHeightCur);

                PmoveState y3 = NewPs();
                y3.GroundEntityNum = 0; y3.StatusBits = 0x8; y3.ViewHeightCur = 100f;
                y3.ViewH = y1.ViewH;
                Pmove.UpdateStance(y3, tune, dt);
                Check(Math.Abs(y3.ViewHeightCur - 91.234375f) < 0.01f,
                    "Y3: 趴姿(eFlags 0x8) ×w97C=1.1", "h=" + y3.ViewHeightCur);

                PmoveState y4 = NewPs();
                y4.GroundEntityNum = 0x7FF; y4.ViewHeightCur = 0f;
                y4.ViewH = y1.ViewH;
                Pmove.UpdateStance(y4, tune, dt);
                Check(Math.Abs(y4.ViewHeightCur - 5.1f) < 0.01f,
                    "Y4: 空中 +2.56·dt·255 = 5.1", "h=" + y4.ViewHeightCur);

                PmoveState y5 = NewPs();
                y5.GroundEntityNum = 0; y5.ViewHeightCur = 255f;
                y5.ViewH = new float[] { 6f, 5f, 4f, 10f, 8f, 7f, 0f, 0f, 0f, 0f, 1f, 1f };
                Pmove.UpdateStance(y5, tune, dt);
                Check(y5.ViewHeightCur == 0f, "Y5: w968==0 FAST 路径 −255 → 0", "h=" + y5.ViewHeightCur);

                PmoveState y6 = NewPs();
                y6.GroundEntityNum = 0; y6.ViewHeightCur = 300f;
                y6.ViewH = y1.ViewH;
                Pmove.UpdateStance(y6, tune, dt);
                Check(y6.ViewHeightCur == 255f, "Y6: clamp ≤255", "h=" + y6.ViewHeightCur);

                PmoveState y7 = NewPs();
                y7.GroundEntityNum = 0; y7.ViewHeightCur = 100f;
                y7.ViewHeightBase = 100; y7.StanceTransition = 1;
                y7.ViewH = y1.ViewH;
                Pmove.UpdateStance(y7, tune, dt);
                Check(Math.Abs(y7.ViewHeightCur - 99.6609f) < 0.02f && y7.StanceTransition == 1,
                    "Y7: 过渡 mC=base·dt/frac（未提交）", "h=" + y7.ViewHeightCur);

                PmoveState y8 = NewPs();
                y8.GroundEntityNum = 0; y8.ViewHeightCur = 100f;
                y8.ViewHeightBase = 60; y8.StanceTransition = 1;
                y8.ViewH = new float[] { 2f, 2f, 2f, 50f, 50f, 50f, 4f, 0.6f, 0f, 5f, 1f, 1f };
                Pmove.UpdateStance(y8, tune, dt);
                Check(Math.Abs(y8.ViewHeightCur - 112.8646f) < 0.02f && y8.StanceTransition == 0,
                    "Y8: 过渡提交 newH·frac<255 → 清 0x414", "h=" + y8.ViewHeightCur + " flag=" + y8.StanceTransition);
            });

            // ---------- Z. 姿态过渡状态机 0x414560 + SlideMove 修正 ----------
            Try("Z: 姿态过渡", delegate ()
            {
                PmoveState z1 = NewPs();
                Check(Pmove.StancePermit(z1) == 4000, "Z1: 基础时长 4.0s×1000（weaponDef 倍率 1）", "f=" + Pmove.StancePermit(z1));
                z1.Ability594 = 0x8000;
                Check(Pmove.StancePermit(z1) == 0, "Z2: Ability594 bit15 → 0", null);

                PmoveState z3 = NewPs();
                Check(Pmove.ComputeStanceDuration(z3, 0) == 4000, "Z3: begin==0 → F", null);

                PmoveState z4 = NewPs();
                PmoveCmd c4 = Cmd(0, 0, 0, 2, 0);
                c4.ServerTimeMs = 5000;
                z4.LegacyE4 = 0x401;   // (E4>>10)&3 == 1 → 旋转后 2
                Pmove.BeginStanceTransition(z4, ref c4, 4000);
                Check(z4.St294Duration == 4000 && z4.St28CBeginTick == 5000 && (z4.PmFlags & 0x4000) != 0,
                    "Z4: Begin 写 dur/begin/0x4000", "f=0x" + z4.PmFlags.ToString("X"));
                Check(((z4.LegacyE4 >> 10) & 3) == 2 && z4.LegacyEC == 5000 + 0x32,
                    "Z4b: LegacyE4 旋转 + LegacyEC=tick+0x32", "e4=0x" + z4.LegacyE4.ToString("X"));

                PmoveState z5 = NewPs();
                PmoveCmd c5 = Cmd(0, 0, 0, 2, 0);
                z5.PmFlags = 0x4000;
                Pmove.CommitStanceTransition(z5, ref c5);
                Check((z5.PmFlags & 0x4000) == 0 && z5.StanceChangeMs == 1,
                    "Z5: Commit 清 0x4000，蹲键仍按 → St284=1", null);

                PmoveState z6 = NewPs();
                Check(Pmove.StanceBlockStart(z6, 0, 0x60), "Z6: forward<=0x69 阻止", null);
                Check(Pmove.StanceBlockStart(z6, 0x1CC35, 0x70), "Z6b: buttons&0x1CC35 阻止", null);
                PmoveState z6c = NewPs();
                Check(!Pmove.StanceBlockStart(z6c, 0, 0x70), "Z6c: 正常站姿不阻止", null);

                // 完整流程：地面 + 蹲键按下 + 前进 → Begin
                PmoveState z7 = NewPs();
                z7.GroundEntityNum = 0;
                z7.PmFlags = 0;
                PmoveCmd c7 = Cmd(0, 0, 0, 2, 0);
                c7.Forward = 0x70; c7.ServerTimeMs = 1000;
                Pmove.UpdateStanceState(z7, ref c7, null);
                Check((z7.PmFlags & 0x4000) != 0 && z7.St294Duration == 4000,
                    "Z7: 蹲键+前进 → 开始过渡（dur 4000>1000）", "f=0x" + z7.PmFlags.ToString("X"));

                PmoveCmd c8 = Cmd(0, 0, 0, 0, 0);
                c8.ServerTimeMs = 6000;    // now-begin = 5000 >= dur
                Pmove.UpdateStanceState(z7, ref c8, null);
                Check((z7.PmFlags & 0x4000) == 0 && z7.St288Pending == 1,
                    "Z8: 到期 → Commit + St288=1", "f=0x" + z7.PmFlags.ToString("X"));

                Check(Pmove.StanceClearanceOK(NewPs(), null), "Z9: flags&3==0 → 净空直接真", null);

                // Slide/Clip 修正
                PmVec v = new PmVec(100f, 0f, 0f);
                Pmove.ClipVelocitySingle(ref v, new PmVec(-1f, 0f, 0f));
                Check(Math.Abs(v.X + 0.1f) < 0.001f,
                    "Z10: ClipVelocity 无 d<0 门（100 → -0.1）", "vx=" + v.X);

                PmVec pv = new PmVec(10f, 0f, -10f);
                Pmove.ProjectVelocity(ref pv, new PmVec(0f, 0f, 1f));
                Check(Math.Abs(pv.Z) < 0.001f && Math.Abs(pv.X - 10f) < 0.001f,
                    "Z11: ProjectVelocity 斜面投影", "v=" + pv.X + "," + pv.Y + "," + pv.Z);
            });

            // ---------- AA. 入口门：落地缩放 / 空中愿望速度 ----------
            Try("AA: 入口门", delegate ()
            {
                // t==0，落点低于起点 18 以上（d4+18 > z）→ 0.65 / 0x708
                PmoveState a1 = NewPs();
                a1.Origin = new PmVec(0f, 0f, -100f);
                a1.FallStartZ = 0f;
                a1.Velocity = new PmVec(100f, 100f, -50f);
                Pmove.LandingScale(a1, tune);
                Check(Math.Abs(a1.Velocity.X - 65f) < 0.01f && a1.WeaponTimeMs == 0x708,
                    "AA1: d4+18>z → scale 0.65 / 0x708", "vx=" + a1.Velocity.X);

                // 落点比起跳点高 18 以上 → 0.5 / 0x4B0（★复核：相等/无序走 0.5）
                PmoveState a2 = NewPs();
                a2.Origin = new PmVec(0f, 0f, 100f);
                a2.FallStartZ = 0f;
                a2.Velocity = new PmVec(100f, 0f, 0f);
                Pmove.LandingScale(a2, tune);
                Check(Math.Abs(a2.Velocity.X - 50f) < 0.01f && a2.WeaponTimeMs == 0x4B0,
                    "AA2: d4+18<=z → scale 0.5 / 0x4B0", "vx=" + a2.Velocity.X);

                // 边界相等 d4+18 == z → 0.5
                PmoveState a3 = NewPs();
                a3.Origin = new PmVec(0f, 0f, 18f);
                a3.FallStartZ = 0f;
                a3.Velocity = new PmVec(100f, 0f, 0f);
                Pmove.LandingScale(a3, tune);
                Check(Math.Abs(a3.Velocity.X - 50f) < 0.01f, "AA3: 相等边界 → 0.5", "vx=" + a3.Velocity.X);

                // t>0x708 → 清 0x2000、FallStartZ=0、0.65
                PmoveState a4 = NewPs();
                a4.PmFlags = 0x2000;
                a4.WeaponTimeMs = 0x709;
                a4.Origin = new PmVec(0f, 0f, 0f);
                a4.Velocity = new PmVec(100f, 0f, 0f);
                Pmove.LandingScale(a4, tune);
                Check((a4.PmFlags & 0x2000) == 0 && a4.FallStartZ == 0f && Math.Abs(a4.Velocity.X - 65f) < 0.01f,
                    "AA4: t>0x708 → 清 0x2000 + 0.65", null);

                // 1..0x708 之间 → no-op
                PmoveState a5 = NewPs();
                a5.WeaponTimeMs = 100;
                a5.Velocity = new PmVec(100f, 0f, 0f);
                Pmove.LandingScale(a5, tune);
                Check(a5.Velocity.X == 100f, "AA5: 1..0x708 不改速度", null);

                // 空中愿望速度：满前推 = speed（mag 与 amax 相消的等价形式）
                PmoveState a6 = NewPs();
                PmoveCmd af = Cmd(127, 0, 0, 0, 0);
                float aw = Pmove.WishSpeedAir(a6, ref af, tune);
                Check(Math.Abs(aw - 190f) < 0.01f, "AA6: 空中满推 → 190", "w=" + aw);

                // 空中 slowGate ×0.4
                PmoveState a7 = NewPs();
                a7.PmFlags = PmFlags.AdsMoveSlow;
                float aw2 = Pmove.WishSpeedAir(a7, ref af, tune);
                Check(Math.Abs(aw2 - 76f) < 0.01f, "AA7: 空中 slowGate ×0.4", "w=" + aw2);
            });
        }

        /// <summary>确定性伪随机（自测用；不依赖 Random 的跨版本实现差异）。</summary>
        private sealed class Lcg
        {
            private uint _s;
            public Lcg(uint seed) { _s = seed == 0u ? 1u : seed; }
            public uint Next() { _s = _s * 1664525u + 1013904223u; return _s; }
            public float F(float lo, float hi)
            {
                float u = (Next() >> 8) / 16777216f;   // [0,1)
                return lo + (hi - lo) * u;
            }
        }
    }
}
