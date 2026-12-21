// CODOL Combat Server v0.1 -- 共享模拟层（Pmove）· 自研实现
//
// 这是"逻辑侧"的第一块：把 3.19 客户端里那套**共享**移动模拟按反解出的结构重写一遍。
// 不是纯模拟（瞬时速度），也不是照抄某份代码：结构、调用顺序、判定位、归一化公式都来自
// RE_319_COPY_20261115/PMOVE_MILESTONE_20261115.md 记录的地址与字节；**没有一行代码来自
// CoD4x/IW4x**。
//
// 证据分级（每个常数/每个分支都标明）：
//   [RE]      反解里直接读到的：地址 + 指令 + 数值（见里程碑 2 的常量表）
//   [SERVER]  客户端不生产、由服务端供给的值（ps->speed / ps->gravity 等，见里程碑 2 §边界结论）
//   [HYP]     结构对得上但常数没取到 —— **必须**用客户端 oracle 校验后才能当结论
//
// 已实现：wishspeed 归一化、加速、摩擦、重力、贴地/空中分派、冲刺/姿位/ADS 判定位、
//         计时器递减、滑移 + 平面裁剪（Step 上台阶未实现，见 StepSlideMove 注释）。
// 未实现（如实标注）：地图 BSP/Clip 真实碰撞（由 IPmoveWorld 注入）、PmoveSingle 里两处
//         运行时解码的间接调用（AngleVectors 等，静态不可解）。
using System;

namespace Codol.Combat.Engine
{
    // ============================================================ 向量

    /// <summary>引擎侧的 float3。用 float 而不是 double，是为了和客户端 Pmove 的精度一致。</summary>
    public struct PmVec
    {
        public float X, Y, Z;

        public PmVec(float x, float y, float z) { X = x; Y = y; Z = z; }

        public static PmVec Zero { get { return new PmVec(0f, 0f, 0f); } }

        public static PmVec operator +(PmVec a, PmVec b) { return new PmVec(a.X + b.X, a.Y + b.Y, a.Z + b.Z); }
        public static PmVec operator -(PmVec a, PmVec b) { return new PmVec(a.X - b.X, a.Y - b.Y, a.Z - b.Z); }
        public static PmVec operator *(PmVec a, float s) { return new PmVec(a.X * s, a.Y * s, a.Z * s); }

        public static float Dot(PmVec a, PmVec b) { return a.X * b.X + a.Y * b.Y + a.Z * b.Z; }
        public static PmVec Cross(PmVec a, PmVec b)
        {
            return new PmVec(a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X);
        }
        public static float Length(PmVec a) { return (float)Math.Sqrt(a.X * a.X + a.Y * a.Y + a.Z * a.Z); }
        public static float Length2D(PmVec a) { return (float)Math.Sqrt(a.X * a.X + a.Y * a.Y); }

        /// <summary>等价 0x40B5C0 VectorNormalize：归一化并返回原长度。</summary>
        public static float Normalize(ref PmVec v)
        {
            float len = Length(v);
            if (len <= 1e-6f) { v = Zero; return 0f; }
            v = v * (1f / len);
            return len;
        }

        public override string ToString()
        {
            return "(" + X.ToString("0.###") + ", " + Y.ToString("0.###") + ", " + Z.ToString("0.###") + ")";
        }
    }

    // ============================================================ 常量与调参

    /// <summary>
    /// Pmove 参数。每一项都带证据等级；[HYP] 项必须用客户端 oracle 校验后才可当结论。
    /// </summary>
    public sealed class PmoveTuning
    {
        // ---- [RE] 反解直接读到的常数 ----
        /// <summary>[RE] Pmove 单步封顶：0x41DCD0 循环里 dt 封顶 0x42 ms（66ms）。</summary>
        public float MaxStepMs = 66f;
        /// <summary>[RE] 摇杆满量程：0xDE8058 = 127.0（wishspeed 归一化的分母）。</summary>
        public float StickMax = 127f;
        /// <summary>[RE] 0xDE7F80 = 0.4：冲刺/倾斜/部署武器条件下的速度系数。</summary>
        public float SlowSpeedScale = 0.4f;
        /// <summary>[RE] 0xDE7F10 = 1.5：另一条速度系数（0x414DE0 分支）。</summary>
        public float SprintSpeedScale = 1.5f;
        /// <summary>[RE] 0x4157FD 压入 0xDADA68 = 8.0 作为 PM_Accelerate 的 accel 实参。</summary>
        public float Accelerate = 8f;
        /// <summary>[RE] 0xDE7C08 / 0xDBEE44 = 100.0：加速阶段 speedspeed 的截断阈值。</summary>
        public float AccelerateClamp = 100f;
        /// <summary>[RE] 0xDE7B70 = 0.5：半重力/半插值。</summary>
        public float HalfFactor = 0.5f;

        // ---- [SERVER] 客户端只消费、服务端必须给的值 ----
        /// <summary>[SERVER] ps+0xB0 speed（int）：基础行走速度。</summary>
        public int BaseSpeed = 190;
        /// <summary>[SERVER] ps+0xA4 gravity（int）：重力加速度，单位/s²。</summary>
        public int Gravity = 800;
        /// <summary>[SERVER] 起跳竖直速度（仅 UseClientJumpModel=false 时使用）。</summary>
        public float JumpVelocity = 220f;
        /// <summary>[RE] 跳跃高度系数 H=39.0f（0xDE88B0），vz = sqrt(2*gravity*H)（0x40C5AF）。</summary>
        public float JumpHeight = 39f;
        /// <summary>[RE] 起跳冷却：commandTime - ps+0xD0 >= 500ms（0x40C810 的 PM_CheckJump）。</summary>
        public int JumpCooldownMs = 500;
        /// <summary>[RE] 用客户端跳跃公式（sqrt(2*g*H)）而不是旧常量。默认开。</summary>
        public bool UseClientJumpModel = true;

        // ---- [HYP] 结构对上、常数没取到 ----
        /// <summary>
        /// [RE] 是否让 pm_flags 0x40 影响速度：0x414DE0 里 `pm_flags & 0x40` 成立时 ×0.4（0xDE7F80）。
        /// 0x41B000 的置位条件包含 flags&0x10（ADS）与 status/weaponState 判据，所以这条是"ADS 减速"，
        /// **不是冲刺**（旧版把它当冲刺是错的）。默认照客户端行为启用。
        /// </summary>
        public bool SlowFlagAffectsSpeed = true;
        /// <summary>[RE] 地面摩擦系数 5.5：0x4149F8 `fmul qword [0xDE87A0]`（f64=5.5）。</summary>
        public float Friction = 5.5f;
        /// <summary>[RE] 摩擦控制速度下限 100：0x41499E 读 float [0xDBEE44]=100（f32）。</summary>
        public float StopSpeed = 100f;
        /// <summary>[RE] 空中加速度 1.0：0x4159A5 `fld1` → PM_Accelerate 的 accel 实参。</summary>
        public float AirAccelerate = 1f;
        /// <summary>
        /// [RE] 0x4149B0：`pm_flags &amp; 0x80` 时摩擦控制量 ×0.3（double 0xDE7EB0）。
        /// 该位的语义未知（不是 0x40 的"冲刺"位），但常数与判据是确定的。
        /// </summary>
        public float FrictionScaleOnFlag80 = 0.3f;
        /// <summary>
        /// [RE] g_gametype 前缀为 dmz/tdmz 时的移动速度档（0x415690 闸门内）：
        /// `cmd.buttons &amp; 2` → ×1.5（0xDE7F10），否则 ×0.5（0xDE7B70）；ws==0 时先取 1.5（0xDADA7C）。
        /// 默认关：本服 gametype 不一定是 dmz/tdmz，开启前需确认模式。
        /// </summary>
        public bool DmzMoveScales = false;
        /// <summary>
        /// 是否由 Pmove 自己积分 ADS 比例（0x422A90）。服务端把武器/快照侧的权威 ADS 比例
        /// 反向喂进 Pmove 时应关掉（否则每帧被本文件的 HYP 速率覆盖）。
        /// </summary>
        public bool IntegrateAdsFraction = true;
        /// <summary>
        /// [RE] ADS 速率单位是"每毫秒"：weaponDef+0xD08（进入）/ +0xD0C（退出），
        /// 实测值 0.00125..0.1111（0.004 ≈ 250ms）。没有武器表时用这个回退值。
        /// </summary>
        public float AdsRateFallbackPerMs = 0.004f;
        /// <summary>[HYP] status&amp;0xC00 分支的 dvar 速率（[0x1975B6C]+0xC）运行时值未取。</summary>
        public float AdsRateStatusPerMs = 0.004f;

        // ---- 尺寸 ----
        /// <summary>[HYP] 玩家包围盒（服务端碰撞用；客户端 capsule 参数未取）。</summary>
        public PmVec Mins = new PmVec(-15f, -15f, 0f);
        public PmVec Maxs = new PmVec(15f, 15f, 72f);
        /// <summary>[RE] 上台阶高度 18：0xDE81BC（f32=18），见 0x4212F4。</summary>
        public float StepSize = 18f;
        /// <summary>[RE] `pm_flags &amp; 1`（蹲伏）时的上台阶高度 10：0xD599EC（f32=10），见 0x4212CD。</summary>
        public float DuckStepSize = 10f;
        /// <summary>
        /// [RE] 0x421220 PM_StepSlideMove 的上台阶分支：默认开。关掉就退化成纯 slide
        /// （旧行为，便于对比/排查）。
        /// </summary>
        public bool EnableStepUp = true;
        /// <summary>[RE] 0x1974558=1：落地减速（0x40C320）启用。</summary>
        public bool LandingScaleEnabled = true;

        public static PmoveTuning Default { get { return new PmoveTuning(); } }
    }

    // ============================================================ 输入 / 状态

    /// <summary>usercmd 的 Pmove 视角子集（字段偏移见里程碑 3：+0x1A fwd、+0x1B right、+0x1C up、+0x34 buttons）。</summary>
    public struct PmoveCmd
    {
        public int ServerTimeMs;
        public sbyte Forward;     // cmd+0x1A
        public sbyte Right;       // cmd+0x1B
        public sbyte Up;          // cmd+0x1C
        public uint Buttons;      // cmd+0x34
        public int Yaw;           // 16-bit 角度单位（360/65536）
        public int Pitch;
        public int WeaponIndex;
    }

    /// <summary>
    /// 移动所需的 PlayerState 子集。字段偏移全部来自里程碑 2/3 的实证表；
    /// 注释里的 ps+0xXX 是客户端侧的偏移，服务端结构体不必同布局，但**语义与取值范围必须一致**。
    /// </summary>
    public sealed class PmoveState
    {
        public int PmType;                 // ps+0x04：0=normal(玩家) 1/9=dead 2/3=spectator 4/7/8=other 5=prone
        public int PmFlags;                // ps+0x0C
        public PmVec Origin;               // ps+0x30
        public PmVec Velocity;             // ps+0x3C
        public int GravityInt;             // ps+0xA4（int）
        public int SpeedInt;               // ps+0xB0（int）
        public int StatusBits;             // ps+0x104（&0xC00 / &8 两处判据）
        public int WeaponIndex;            // ps+0x3F8
        public int AltWeaponIndex;         // ps+0x3E4
        public int WeaponState;            // ps+0x2CC（槽 0 的 +0x10）
        public float AdsRateInPerMs;       // [SERVER] 来自 weaponDef+0xD08（0.002..0.111）
        public float AdsRateOutPerMs;      // [SERVER] 来自 weaponDef+0xD0C
        public int GroundEntityNum = 0x7FF; // ps+0xC0：0x7FF = 无地面
        public PmVec GroundNormal;         // pml->groundNormal（上台阶阈值 0.9 用）
        public float AdsFraction;          // ps+0x404
        public float ViewHeightCur;        // ps+0x408（每 tick 输出）
        public float AdsZeroField;         // ps+0x40C（ADS 每 tick 无条件清 0，不是视角目标）
        public int ViewHeightBase;         // ps+0x410（视角高度基准；0 → 服务端默认 60）
        public int StanceTransition;       // ps+0x414（由 0x423060 写，不由 ADS 写）
        public int Stance;                 // ps+0x16C（0=站；0x16 特殊，0x414120 返回 3）
        public int CommandTimeMs;          // ps+0xD0（跳跃冷却的时间戳载体）
        public int WeaponTimeMs;           // ps+8（跳跃落地后清零）
        public int StanceChangeMs;         // ps+0x284（跳跃清零）
        public int PmTime;                 // ps+0x578（1/100 秒，封顶 10000）
        public float Lean;                 // ps+0xA8
        public int JumpTimeMs;             // pm+0xD4（float 语义；仅计时器，不再是跳跃冷却）
        public uint PrevButtons;           // pm+0x34：上一条 cmd 备份里的 buttons
        public sbyte PrevForward;          // pm+0x4A：oldcmd.forwardmove
        public sbyte PrevRight;            // pm+0x4B：oldcmd.rightmove

        // ---- 武器/视角/包围盒（每 tick 步骤 0x421DE0 / 0x419A20 / 0x417D10）----
        /// <summary>weaponDef+0x92C（瞄准类别：数据里只有 0 与 2/3）。0 = 非瞄准武器。</summary>
        public int WeaponAimClass92C;
        /// <summary>weaponDef+0x908 / +0x90C（fA / fB 愿望速度乘子）；没有武器表时 1.0。</summary>
        public float MoveScaleA = 1f;
        public float MoveScaleB = 1f;
        public int WeaponClass;            // weaponDef+0x58C（0x4046C0 部署武器判据）
        public int FireType;               // weaponDef+0x598
        /// <summary>pml+0x48 的 flags（bit1 → Accelerate 的 accel 覆写为 1.0）。</summary>
        public int PmlFlags48;
        /// <summary>ps+0x2A8（外部速度标量）；无处注入时按中性 1.0。</summary>
        public float SpeedScale2A8 = 1f;
        /// <summary>ps+0x2A0（0x4046C0 的计时量）；服务端不建模时 0 ⇒ 判据恒假。</summary>
        public int DeployedTimer2A0;
        /// <summary>ps+0x418：0x421C60 的 early-out 状态；1 且 status&amp;0xC00==0 → 不可用。</summary>
        public int Status418;
        /// <summary>ps+0x400：bit5 参与 canUse；bit1 选主/副武器索引。</summary>
        public int Flags400;
        /// <summary>ps+0x596（能力位；bit0 决定冲刺 0.75 分支）。</summary>
        public int Ability596;
        /// <summary>pml+0x2C：walking（0x41483A 判据）；服务端由上一 tick 的 OnGround 维护。</summary>
        public bool PmlWalking;
        /// <summary>ps+0x574：0x10000 摩擦分支的除数（语义 [UNKNOWN]，0 时跳过该分支）。</summary>
        public int Field574;
        // ---- 0x414560 姿态/lean 过渡状态机（ps+0x284..0x294）----
        public int St288Pending;           // ps+0x288
        public int St290SavedTick;         // ps+0x290
        public int St28CBeginTick;         // ps+0x28C
        public int St294Duration;          // ps+0x294
        public int Ability590;             // ps+0x590（bit31）
        public int Ability594;             // ps+0x594（bit15/bit30）
        public int Ability598;             // ps+0x598（bit11）
        public float StanceBlendAC = 1f;   // ps+0xAC（0x410600 缩放）
        public float WeaponStanceMul910 = 1f; // weaponDef+0x910
        public int LegacyE4;               // ps+0xE4
        public int LegacyEC;               // ps+0xEC
        public int TraceIndex128;          // pm+0x128
        public int ContentMask5C;          // pm+0x5C
        /// <summary>weaponDef +0x950..+0x97C 的 12 个视角高度输入（0x423060）。</summary>
        public float[] ViewH = new float[] { 5f, 3.5f, 2f, 6f, 6f, 6f, 4f, 0.6f, 0f, 5f, 1.05f, 1.1f };
        public float ViewPitchDeg;         // ps+0x160
        public float ViewYawDeg;           // ps+0x164
        public float ViewRollDeg;          // ps+0x168
        public float ViewZOffset;          // ps+0x170
        /// <summary>ps+0xD4：跳跃起点 z（落地缩放 0x40C320 的比较对象）。</summary>
        public float FallStartZ;
        /// <summary>pm+0xE4..0xF8 的 trace 包围盒（0x417D10 每 tick 重算）。</summary>
        public bool HasBounds;
        public PmVec BoundsMins;
        public PmVec BoundsMaxs;
        public int TimerA;                 // pm+0xD8
        public int TimerB;                 // pm+0xE0

        // 事件环：ps+0x108 序号 + ps+0x10C 起 4 槽 × 8B {type, parm}
        public int EventSeq;
        public int[] EventType = new int[4];
        public int[] EventParm = new int[4];

        public bool OnGround { get { return GroundEntityNum != 0x7FF; } }

        public void EmitEvent(int type, int parm)
        {
            int i = EventSeq & 3;
            EventType[i] = type;
            EventParm[i] = parm;
            EventSeq = (EventSeq + 1) & 0xFF;
        }
    }

    // ---- pm_flags 位（里程碑 2/3 里出现过并被使用的位）----
    public static class PmFlags
    {
        public const int Frozen = 0x00000008;      // [RE] 0x414AD0 开头 test byte[ps+0xC],8 → 直接返回
        public const int Duck = 0x00000001;        // [RE] 0x4212CD：置位时上台阶高度用 10（0xD599EC）而不是 18（0xDE81BC）
        public const int AimDownSights = 0x00000010; // [RE] 0x422A90 用它决定 ADS 比例加/减
        public const int AimMoveLock = 0x00000200; // [RE] 0x421FFE 置 0x210=0x10|0x200；0x41C9C0 清
        public const int AdsMoveSlow = 0x00000040; // [RE] 0x41B000 在 flags&0x10(ADS) 且 status&0xC00==0 且 weaponState∉{8..12} 时置位；0x414DE0 见到它 ×0.4
        public const int JumpDisallow = 0x00000400; // [RE] 0x40C810 PM_CheckJump：pm_flags 含此位则禁止跳（旧实现误当"跳通道"）
        public const int NoGravity = 0x00000800;   // [RE] 0x420950：置位时跳过重力积分
        public const int Respawned = 0x00002000;   // [RE] 0x419660 会清它；快照侧 PmFlagRespawned=1<<10 是另一个字段
    }

    public static class PmTypes
    {
        // [RE 2026-11-18 定案] pm_type 跳表在 0x41D03D..0x41D051：
        //   0x41D03D  8B 46 04   mov  eax, [esi+4]          ; eax = pm_type
        //   0x41D047  48         dec  eax                   ; ★ index = pm_type - 1
        //   0x41D048  83 F8 08   cmp  eax, 8
        //   0x41D04B  0F 87 ..   ja   0x41D2F3              ; 0 或 >9 → 默认分支
        //   0x41D051  FF 24 85   jmp  [eax*4 + 0x41DB1C]
        //
        // 跳表 0x41DB1C：[0]1→0x41D1C7 [1]2→0x41D0C9 [2]3→0x41D128 [3]4→0x41D2F3
        //               [4]5→0x41D058 [5]6→0x41D187 [6]7→0x41D2F3 [7]8→0x41D2F3 [8]9→0x41D1C7
        //
        // ★★ pm_type=0 **走默认分支 0x41D2F3**，那里调 0x416E20 + 0x41FE50，
        //    而地面移动落在 0x415B70（见 vz_writes.md：pm_type 4/7/8 → 0x41D2F3 → 0x415B70）。
        //    ⇒ **pm_type=0 有完整的通用地面移动**。
        //    pm_type=5 走的是 0x415690（PM_WalkMove，另一套走法），不是唯一能动的分支。
        //
        // ★ 实证（REF_LOBBY_KIT/run_20261017_1720.txt，可玩正样本的参考实现）：
        //    第 19→20 轮 pm_type=0 且 origin 从 (-109.5,-410.2,-127.0) 变到
        //    (-79.5,-408.1,-127.0)、vel=(-1.0,0.6,0.0) —— **pm_type=0 下客户端确实在动**。
        //    ⇒ 服务端发 0 是正确的，不要改成 5。
        //
        // [曾误判] 2026-11-18 一度把 Normal 改成 5 并声称"0 不跑地面移动"，已回退。
        public const int Normal = 0;          // 默认分支 0x41D2F3 → 0x415B70 通用地面移动
        public const int Dead = 1;
        public const int Spectator = 2;
        public const int Intermission = 3;
        public const int Other = 4;
        public const int Prone = 5;           // 0x41D058 → 0x415690 PM_WalkMove
        public const int PlayerAlt = 6;       // 0x41D187 无移动
        public const int Other7 = 7;
        public const int Other8 = 8;
        public const int DeadAlt = 9;
        /// <summary>玩家默认类型 = Normal(0)。</summary>
        public const int Player = Normal;

        /// <summary>
        /// 服务端内部 pm_type → 线上 pm_type。
        /// 目前二者一致（内部也用 0），保留此函数以便将来单独标定时不必改调用点。
        /// </summary>
        public static int ToClient(int serverPmType) { return serverPmType; }
    }

    // ============================================================ 世界（碰撞注入点）

    public struct PmTrace
    {
        public bool StartSolid;
        public bool AllSolid;
        public float Fraction;
        public PmVec Normal;
        public int EntityNum;
    }

    /// <summary>
    /// 碰撞注入点。客户端里这一步是 0x46E780 CM_BoxTrace（capsule/box，37 个调用点）；
    /// 本工程**没有**地图 BSP/Clip 解析，所以由外部实现提供，默认见 <see cref="GroundPlaneWorld"/>。
    /// </summary>
    public interface IPmoveWorld
    {
        bool Trace(PmVec start, PmVec end, PmVec mins, PmVec maxs, out PmTrace result);
    }

    /// <summary>
    /// 只有一张水平地面（z &lt;= groundZ 视为实心）。用于离线自测与"没有地图"的兜底；
    /// 它**不是**真实碰撞，不能当作地图行为已实现。
    /// </summary>
    public sealed class GroundPlaneWorld : IPmoveWorld
    {
        public float GroundZ;
        public GroundPlaneWorld(float groundZ) { GroundZ = groundZ; }

        public bool Trace(PmVec start, PmVec end, PmVec mins, PmVec maxs, out PmTrace result)
        {
            result = new PmTrace();
            result.EntityNum = 0x7FF;
            result.Normal = new PmVec(0f, 0f, 1f);
            float startBottom = start.Z + mins.Z;
            float endBottom = end.Z + mins.Z;
            const float eps = 0.001f;

            // 起点已陷进地面（严格低于）才算 all-solid；恰好贴着地面是正常站立。
            if (startBottom < GroundZ - eps)
            {
                result.StartSolid = true;
                result.AllSolid = true;
                result.Fraction = 0f;
                return true;
            }
            if (endBottom < GroundZ)
            {
                float denom = startBottom - endBottom;
                result.Fraction = denom <= 1e-6f ? 0f : (startBottom - GroundZ) / denom;
                if (result.Fraction < 0f) result.Fraction = 0f;
                if (result.Fraction > 1f) result.Fraction = 1f;
                return true;
            }
            result.Fraction = 1f;
            return false;
        }
    }

    // ============================================================ Pmove 本体

    /// <summary>按客户端 0x41CB40 PMoveSingle 的顺序重写的移动模拟。</summary>
    public static class Pmove
    {
        /// <summary>把一串 usercmd 推进世界；单步封顶 <see cref="PmoveTuning.MaxStepMs"/>。</summary>
        public static void RunSequence(PmoveState ps, PmoveCmd[] cmds, IPmoveWorld world, PmoveTuning tune)
        {
            if (cmds == null) return;
            if (tune == null) tune = PmoveTuning.Default;
            for (int i = 0; i < cmds.Length; i++)
            {
                int target = cmds[i].ServerTimeMs;
                // 离线自测/没有 cmd 时间：保持一 cmd 一步。
                if (target <= 0)
                {
                    SingleStep(ps, ref cmds[i], world, tune);
                    continue;
                }

                // [RE] 0x41DD1E-0x41DD2D：ps->commandTime 夹到 cmd.serverTime-1000。
                // 第一包没有历史 commandTime：只补一个最大子步（避免从 0 补 1000ms）。
                if (ps.CommandTimeMs == 0)
                    ps.CommandTimeMs = Math.Max(0, target - (int)tune.MaxStepMs);
                if (target - ps.CommandTimeMs > 1000) ps.CommandTimeMs = target - 1000;

                // [RE] 0x41DD40：while (ps->commandTime != cmd.serverTime) {
                //   step = min(cmd.serverTime - ps->commandTime, 0x42); commandTime += step;
                //   PMoveSingle(step);
                // }
                int guard = 0;
                while (ps.CommandTimeMs != target && guard++ < 512)
                {
                    int stepMs = target - ps.CommandTimeMs;
                    if (stepMs <= 0) break;
                    if (stepMs > tune.MaxStepMs) stepMs = (int)tune.MaxStepMs;
                    ps.CommandTimeMs += stepMs;
                    SingleStep(ps, ref cmds[i], world, tune, stepMs / 1000f);
                }
            }
        }

        /// <summary>PMoveSingle 的等价实现（0x41CB40）。单步 dt 默认取反解上限 0x42ms。</summary>
        public static void SingleStep(PmoveState ps, ref PmoveCmd cmd, IPmoveWorld world, PmoveTuning tune)
        {
            SingleStep(ps, ref cmd, world, tune, (tune == null ? 0.066f : tune.MaxStepMs / 1000f));
        }

        /// <summary>同上，但由调用方给 dt（秒）。dt 会被夹到 <see cref="PmoveTuning.MaxStepMs"/>。</summary>
        public static void SingleStep(PmoveState ps, ref PmoveCmd cmd, IPmoveWorld world, PmoveTuning tune, float dtSeconds)
        {
            if (ps == null) return;
            if (tune == null) tune = PmoveTuning.Default;

            float dtCap = tune.MaxStepMs / 1000f;
            float dt = dtSeconds;
            if (dt <= 0f) dt = dtCap;
            if (dt > dtCap) dt = dtCap;   // [RE] 0x41DCD0 的步长封顶

            // ---- 0x407EA0 初始化步态（本实现: 步长、面向） ----
            float yawRad = (float)(cmd.Yaw * (2.0 * Math.PI / 65536.0));
            // pml->walking 的 setter 在 0x416BCE 等外圈；服务端用上一 tick 的地面状态近似。
            ps.PmlWalking = ps.OnGround;

            // ---- 0x41C9C0 cmd 前后帧 fwd/right 幅值边沿（清 0x200 / 事件 0x18） ----
            UpdateCmdEdge(ps, ref cmd);

            // ---- 0x414120 PM_GetStance / 0x423060 视角高度 ----
            UpdateStance(ps, tune, dt, cmd.Forward, cmd.Right);

            // ---- 0x41AA90 / 0x419A20 视角编排（写 ps+0x160/164/168） ----
            UpdateViewAngles(ps, ref cmd);

            // ---- 0x4147A0：ps+0x578 (pm_time) 以 1/100 秒递增，封顶 10000 ----
            ps.PmTime = Math.Min(10000, ps.PmTime + (int)(dt * 100f));

            // ---- pm_type 分派（0x41D03D 跳表） ----
            int pmt = ps.PmType;
            bool playerFlow = pmt == PmTypes.Normal || pmt == PmTypes.Other ||
                              pmt == PmTypes.Prone || pmt == PmTypes.PlayerAlt ||
                              pmt == PmTypes.Other7 || pmt == PmTypes.Other8;
            if (playerFlow)
            {
                // 0x421DE0 PM_Weapon（武器状态机在武器模块里；这里只处理与移动相关的标志）
                UpdateWeaponFlags(ps, ref cmd);

                // 0x414560 姿态/lean 过渡状态机
                UpdateStanceState(ps, ref cmd, world);

                // 0x41B000 PM_CheckSprint
                UpdateSprint(ps, ref cmd);

                // 0x419660 PM_DropTimers
                DropTimers(ps, tune, dt);

                // 0x417D10 pmove trace 包围盒（pm_type 5 的 0,0,4 / 8,8,12）
                UpdatePlayerBounds(ps, ref cmd, tune);

                // pm_type 6 = 无移动，只跑上面的武器/计时器（0x41D187）。
                // 0/4/7/8：默认地面/空中（0x415B70/0x415840）；
                // 5：prone/特殊（0x415690 链）；两者在本实现共用 Move，
                // 差异由 Friction 的 pm_type==5 分支与后续 prone 盒补全体现。
                if (pmt != PmTypes.PlayerAlt)
                    Move(ps, ref cmd, world, tune, yawRad, dt);
            }
            else if (pmt == PmTypes.Dead || pmt == PmTypes.DeadAlt)
            {
                // 0x41D1C7：只清速度
                ps.Velocity = PmVec.Zero;
            }
            else
            {
                // 2/3 观察者：0x415FE0/0x416230；GetWishSpeed 已做 ×3/×6。
                Move(ps, ref cmd, world, tune, yawRad, dt);
            }

            // ---- 0x422A90 每 tick 只调用一次（原实现调了两次） ----
            if (tune.IntegrateAdsFraction) UpdateAdsFraction(ps, tune, dt);

            // ---- 0x40BDA0 PM_CrashLand（落地）与贴地位 ----
            UpdateGround(ps, world, tune);
            // [RE] PM_CheckJump 的边沿判据：oldbuttons（pm+0x34）来自上一条 cmd。
            ps.PrevButtons = cmd.Buttons;
            ps.PrevForward = cmd.Forward;
            ps.PrevRight = cmd.Right;
        }

        // ------------------------------------------------ 速度相关

        /// <summary>
        /// 0x415080 PM_GetWishSpeed_Ground（WISHSPEED_CLOSURE §2，按 DETAIL_RE_VERIFICATION §1.2/§1.3/
        /// §1.5 修正 fA/fB 极性与 accel 覆写）：
        ///   · 轴权：后退 fwd×0.7、右移 right×0.8；amax=max(|fwdW|,|rightW|)；
        ///   · ws = speed·amax/(|stick|·127)；
        ///   · slowGate(0x40/lean/aimCrouch/部署武器) ×0.4；0x4000 ×1.5；2/3 ×3/×6；否则 StanceFactor；
        ///   · fA&gt;0 且非 slowGate → ×fA；fB&gt;0 → ×fB；0x8000 冲刺；ps+0x2A8；
        ///   · 0x41DE80 能力加成未接（服务端恒 0）。
        /// </summary>
        public static float GetWishSpeed(PmoveState ps, ref PmoveCmd cmd, PmoveTuning tune)
        {
            return GetWishSpeedScaled(ps, ref cmd, tune, 1f);
        }

        private static float GetWishSpeedScaled(PmoveState ps, ref PmoveCmd cmd, PmoveTuning tune, float rightScale)
        {
            float fwd = cmd.Forward;
            float right = cmd.Right * rightScale;
            if (fwd == 0f && right == 0f) return 0f;   // [RE] 0x415144 中立摇杆

            float fwdW = Math.Abs(fwd < 0f ? fwd * 0.7f : fwd);   // 0xDE8600 = 0.7
            float rightW = Math.Abs(right * 0.8f);                 // 0xDE8018 = 0.8
            float amax = Math.Max(fwdW, rightW);
            if (amax == 0f) return 0f;

            float speed = ps.SpeedInt > 0 ? ps.SpeedInt : tune.BaseSpeed;
            // 0x415152..：ws = speed·amax/(|stick|·127)；WalkMove 之后用**未归一化**的
            // (fwd,right) 求模再乘 ws 并归一化，即 mag 与分母相消 ⇒ 有效目标 = speed·amax/127。
            float wish = speed * amax / tune.StickMax;              // 0xDE8058 = 127

            bool aimCrouch = (ps.PmFlags & PmFlags.Duck) != 0 && ps.AdsFraction > 0f;
            bool deployed = IsDeployedWeaponPred(ps);
            bool slow = (tune.SlowFlagAffectsSpeed && (ps.PmFlags & PmFlags.AdsMoveSlow) != 0)
                        || Math.Abs(ps.Lean) > 0f || aimCrouch || deployed;
            if (slow) wish *= 0.4f;                                // 0xDE7F80 = 0.4
            if ((ps.PmFlags & 0x4000) != 0) wish *= 1.5f;          // 0xDE7F10 = 1.5

            if (ps.PmType == PmTypes.Spectator) wish *= 3f;        // 0xDE7BC8
            else if (ps.PmType == PmTypes.Intermission) wish *= 6f;// 0xDE7BD0
            else wish *= StanceFactor(ps);                         // 0x414F40

            // 0x41520B..：武器表乘子（fA 条件乘、fB 恒乘）；WeaponIndex==0 跳过。
            if (ps.WeaponIndex != 0)
            {
                float fA = ps.MoveScaleA;
                float fB = ps.MoveScaleB;
                if (fA > 0f && (ps.PmFlags & PmFlags.AdsMoveSlow) == 0 && !aimCrouch && !deployed)
                    wish *= fA;                                    // 0x415299
                if (fB > 0f) wish *= fB;                           // 0x4152AC
            }

            // 0x4152E0：0x8000 冲刺/姿态表（0x1975DEC 表项静态为 0.0，运行时填充 UNKNOWN）。
            if ((ps.PmFlags & 0x8000) != 0)
            {
                if ((ps.Ability596 & 1) != 0) wish *= 0.75f;       // 0xDE7D58
                // else：冲刺表值 UNKNOWN，按中性 1.0（不乘）。
            }

            wish *= ps.SpeedScale2A8;                              // 0x415315
            // 0x41DE80 能力加成：服务端无该能力模型，x=0 ⇒ 不加也不截断。
            return wish;
        }

        /// <summary>0x414120 StanceClass：ps+0x16C 的量化值 → 0/1/2/3。</summary>
        public static int StanceClass(PmoveState ps)
        {
            int h = ps.Stance;
            if (h == 0x16) return 3;
            if (h == 40) return 2;    // round(ps[0xAC]·40)
            if (h == 11) return 1;    // round(ps[0xAC]·11)
            return 0;
        }

        /// <summary>0x414F40：静止姿态速度因子（站 1.0 / 蹲 0.65 / 低姿 0.15 / 特殊 0.2）。</summary>
        public static float StanceFactor(PmoveState ps)
        {
            switch (StanceClass(ps))
            {
                case 1: return 0.15f;   // 0xDE809C
                case 2: return 0.65f;   // 0xDE8240
                case 3: return 0.20f;   // 0xE6AD88
                default: return 1f;
            }
        }

        /// <summary>
        /// 0x415DA6..：Accelerate 的 accel 实参。默认按姿态 {0:9,1:19,2:12,3:19}；
        /// pml+0x48 bit1 或 pm_flags&amp;0x100 → 1.0；pm_flags&amp;0x80 → ×0.25。
        /// </summary>
        public static float StanceAccel(PmoveState ps)
        {
            float a;
            if ((ps.PmlFlags48 & 2) != 0 || (ps.PmFlags & 0x100) != 0)
            {
                a = 1f;                                             // 0x415DDD fld1
            }
            else
            {
                switch (StanceClass(ps))
                {
                    case 1: a = 19f; break;    // 0xDADA5C
                    case 2: a = 12f; break;    // 0xDAA3C4
                    case 3: a = 19f; break;
                    default: a = 9f; break;    // 0xDADA64
                }
            }
            if ((ps.PmFlags & 0x80) != 0) a *= 0.25f;                // 0xDE7CA0
            return a;
        }

        /// <summary>0x4046C0 部署武器判据（class 13 + fireType 4..6 + ps+0x2A0&gt;0）。</summary>
        public static bool IsDeployedWeaponPred(PmoveState ps)
        {
            if (ps.WeaponClass != 0x0D) return false;
            if (ps.FireType < 4 || ps.FireType > 6) return false;
            return ps.DeployedTimer2A0 > 0;
        }

        /// <summary>
        /// [RE] 0x415727..0x415758（仅 g_gametype 前缀 dmz/tdmz 时执行）：
        /// ws==0 → 1.5（0xDADA7C）；buttons&amp;2 → ×1.5（0xDE7F10），否则 ×0.5（0xDE7B70）。
        /// </summary>
        public static float ApplyDmzScale(float wishspeed, uint buttons)
        {
            if (wishspeed == 0f) wishspeed = 1.5f;
            return wishspeed * (((buttons & 0x2u) != 0) ? 1.5f : 0.5f);
        }

        /// <summary>
        /// 0x4153B0 第二段倍率：`1 + (−0.0/750.0)·ms`。镜像里 0xDE81E8=−0.0、0x081235C0=750.0f，
        /// 所以对任意 ms 恒 1.0；若运行时把 0xDE81E8 补丁成正 K，则变成 `1+(K/750)·ms`（[HYP]，待 oracle）。
        /// </summary>
        public static float CalcSprintSpeedScale(int ms)
        {
            if (ms == 0) return 1f;
            float k = -0f / 750f;
            return k * ms + 1f;
        }

        /// <summary>0x414AD0 PM_Accelerate：wishdir 已归一化。</summary>
        public static void Accelerate(PmoveState ps, PmVec wishdir, float wishspeed, float accel, float dt, PmoveTuning tune)
        {
            if ((ps.PmFlags & PmFlags.Frozen) != 0) return;   // [RE] 0x414AD0 首行

            float current = PmVec.Dot(ps.Velocity, wishdir);
            float add = wishspeed - current;
            if (add <= 0f) return;

            float accelspeed;
            // [RE] 0x414B19：加速基数 = max(wishspeed, 100)。wishspeed<=100 时用 100（0xDBEE44），
            // 否则用 wishspeed 本身；accelspeed = accel*dt*control，仍被 addspeed 截断。
            float control = wishspeed > tune.AccelerateClamp ? wishspeed : tune.AccelerateClamp;
            accelspeed = accel * dt * control;
            if (accelspeed > add) accelspeed = add;
            ps.Velocity = ps.Velocity + wishdir * accelspeed;
        }

        /// <summary>0x414820 PM_Friction（常数已从镜像读出：5.5 / 100 / 0.3 / 5.0）。</summary>
        public static void Friction(PmoveState ps, float dt, PmoveTuning tune)
        {
            // [RE] 0x41483A：walking 时把 z 置 0 再取模长；否则包含 z。
            // pml->walking 的 setter 在 0x416BCE 等外圈；服务端用 ps.OnGround 近似。
            bool walking = ps.OnGround;
            float speed = walking ? PmVec.Length2D(ps.Velocity) : PmVec.Length(ps.Velocity);
            if (speed < 1f)
            {
                ps.Velocity.X = 0f; ps.Velocity.Y = 0f;
                // 0x4148D6 起的早退：vz = (obf bit ? 81.41334 : 0)；未知位按 0。
                ps.Velocity.Z = 0f;
                return;
            }

            // [RE] 0x414950：pm_flags&0x10000 的独立闭式（Field574 语义 [UNKNOWN]）。
            if ((ps.PmFlags & 0x10000) != 0 && ps.Field574 != 0)
            {
                float drop1 = speed / (ps.Field574 * 0.001f) * dt;
                float ns1 = speed - drop1; if (ns1 < 0f) ns1 = 0f;
                float sc1 = ns1 / speed;
                ps.Velocity.X *= sc1; ps.Velocity.Y *= sc1; ps.Velocity.Z *= sc1;
                if (ps.PmType == PmTypes.Prone)
                {
                    float extra = speed * 5f * dt;             // 0x414A0C
                    float ns2 = speed - extra; if (ns2 < 0f) ns2 = 0f;
                    float sc2 = ns2 / speed;
                    ps.Velocity.X *= sc2; ps.Velocity.Y *= sc2; ps.Velocity.Z *= sc2;
                }
                return;
            }

            float drop = 0f;
            // 0x414973/0x41497D/0x414987：非 walking、flags48&2、pm_flags&0x100 都跳过地面项，
            // 但仍走 tail 的 pm_type5 项。
            if (walking && (ps.PmlFlags48 & 2) == 0 && (ps.PmFlags & 0x100) == 0)
            {
                float control = speed < tune.StopSpeed ? tune.StopSpeed : speed;
                // [RE] 0x4149B0：pm_flags & 0x80 → control *= 0.3（0xDE7EB0）
                if ((ps.PmFlags & 0x80) != 0) control *= tune.FrictionScaleOnFlag80;
                drop = control * tune.Friction * dt;
            }

            // [RE] 0x414A0C：仅 pm_type==5（prone/特殊）额外 `drop += speed * 5.0 * dt`
            // （0xDE8440=5.0）。正常玩家 pm_type=0 没有这一项。
            if (ps.PmType == PmTypes.Prone) drop += speed * 5f * dt;
            float newspeed = speed - drop;
            if (newspeed < 0f) newspeed = 0f;
            newspeed /= speed;
            ps.Velocity.X *= newspeed;
            ps.Velocity.Y *= newspeed;
            // [RE] 0x414A80..0x414ABC：三个分量都乘 scale（walking 时 z 本来就是 0）
            ps.Velocity.Z *= newspeed;
        }

        // ------------------------------------------------ 移动

        /// <summary>0x40C320：落地减速（0x2000 置位时调用；t==0 的边界按复核：相等→0.5）。</summary>
        public static void LandingScale(PmoveState ps, PmoveTuning tune)
        {
            float scale = 1f;
            int t = ps.WeaponTimeMs;
            if (t > 0x708)
            {
                ps.PmFlags &= ~0x2000;
                ps.FallStartZ = 0f;
                scale = 0.65f;
            }
            else if (t == 0)
            {
                if (ps.FallStartZ + 18f > ps.Origin.Z)
                {
                    scale = 0.65f; ps.WeaponTimeMs = 0x708;
                }
                else
                {
                    scale = 0.5f; ps.WeaponTimeMs = 0x4B0;
                }
            }
            else
            {
                return;
            }
            if (tune.LandingScaleEnabled)
            {
                ps.Velocity.X *= scale;
                ps.Velocity.Y *= scale;
                ps.Velocity.Z *= scale;
            }
        }

        /// <summary>
        /// 0x414DE0 WishSpeedAir：ws = speed·amax/(|stick|·127)（/mag 因子不能省）；
        /// slow ×0.4；pm_type 2/3 ×3/×6；无地面轴权 0.7/0.8、无 StanceFactor/武器乘子。
        /// </summary>
        public static float WishSpeedAir(PmoveState ps, ref PmoveCmd cmd, PmoveTuning tune)
        {
            float fwd = cmd.Forward, right = cmd.Right;
            if (fwd == 0f && right == 0f) return 0f;
            float amax = Math.Max(Math.Abs(fwd), Math.Abs(right));
            if (amax == 0f) return 0f;
            float speed = ps.SpeedInt > 0 ? ps.SpeedInt : tune.BaseSpeed;
            // 客户端 ws = speed·amax/(|stick|·127)，随后 |wishdir|(=|stick|) 与 ws 相乘再归一化；
            // 服务器直接传归一化后的 wishdir，所以这里用相消后的等价目标 speed·amax/127。
            float ws = speed * amax / tune.StickMax;
            bool slow = (tune.SlowFlagAffectsSpeed && (ps.PmFlags & PmFlags.AdsMoveSlow) != 0)
                        || Math.Abs(ps.Lean) > 0f || IsDeployedWeaponPred(ps);
            if (slow) ws *= 0.4f;
            if (ps.PmType == PmTypes.Spectator) ws *= 3f;
            else if (ps.PmType == PmTypes.Intermission) ws *= 6f;
            return ws;
        }

        private static void Move(PmoveState ps, ref PmoveCmd cmd, IPmoveWorld world, PmoveTuning tune, float yawRad, float dt)
        {
            // [RE] 0x415B8D：落地/着陆缩放先于跳跃/摩擦。
            if ((ps.PmFlags & 0x2000) != 0) LandingScale(ps, tune);
            TryJump(ps, ref cmd, tune);
            // [RE] 0x415BAA：pm_flags&amp;0x4000 时 cmdcopy.rightmove 先 ×0.667（0xDE8BA0）。
            float rightScale = (ps.PmFlags & 0x4000) != 0 ? 0.667f : 1f;
            float wishspeed = ps.OnGround
                ? GetWishSpeedScaled(ps, ref cmd, tune, rightScale)
                : WishSpeedAir(ps, ref cmd, tune);
            // [RE] 0x415727..0x415758：dmz/tdmz 模式下 buttons&2 ? ×1.5 : ×0.5（ws==0 先取 1.5）。
            if (tune.DmzMoveScales) wishspeed = ApplyDmzScale(wishspeed, cmd.Buttons);
            bool frozen = (ps.PmFlags & PmFlags.Frozen) != 0;

            if (!frozen) Friction(ps, dt, tune);

            // [RE] 0x415690（dmz/tdmz 闸门内）：cmd.buttons&0x400 时 up 分量=0x7F（喷射/上移通道）。
            // 本实现的 dmz 分支只做速度倍率，不做 up 分量（默认关，且该模式未验证）；标准跳见 TryJump。

            if (wishspeed > 0f)
            {
                // [RE] 0x415690：forward/right 经视角矩阵旋到世界（本实现用 yaw，Pitch/Roll 不参与水平移动；
                // 客户端那边由被保护的 AngleVectors 完成，见里程碑 2 "静态不闭合的两处"）。
                float fwd = cmd.Forward;
                float right = cmd.Right * rightScale;
                float sin = (float)Math.Sin(yawRad);
                float cos = (float)Math.Cos(yawRad);
                PmVec wishdir = new PmVec(cos * fwd + sin * right, sin * fwd - cos * right, 0f);
                PmVec.Normalize(ref wishdir);
                // [RE] 0x415DA6..：地面 accel 来自姿态表（9/12/19），1.0 覆写，0x80 ×0.25。
                float accel = ps.OnGround ? StanceAccel(ps) : tune.AirAccelerate;
                Accelerate(ps, wishdir, wishspeed, accel, dt, tune);
            }

            // [RE] 客户端顺序：friction → accelerate → 重力 → SlideMove。
            // 地面分支是 Euler（0x415E26 vz -= g*dt）；空中是梯形（0x4209CC，交给 SlideMove）。
            if (!frozen) ApplyGravity(ps, tune, dt);

            SlideMove(ps, world, tune, dt);
        }

        /// <summary>
        /// 0x40C810 PM_CheckJump（标准跳）：
        ///  · pm_type&lt;8；pm_flags 不含 0x4/0x400/0x40000；
        ///  · cmd.buttons &amp; 0x400 的**上升沿**（oldbuttons 同样来自 cmd）；
        ///  · commandTime - ps+0xD0 &gt;= 500ms；
        ///  · vz = sqrt(2 × ps-&gt;gravity × H)，H=39.0f（0xDE88B0 / 0x40C5AF）；
        ///  · 写 ps+0xC0=0x7FF、pm_flags |= 0x2000。
        /// </summary>
        /// <summary>[RE] 0x40C5AF：vz = sqrt(2 × gravity × H)；H 默认 39.0f（0xDE88B0）。</summary>
        public static float JumpVelocityFor(float gravity, PmoveTuning tune)
        {
            if (!tune.UseClientJumpModel) return tune.JumpVelocity;
            if (gravity <= 0f) gravity = tune.Gravity;
            return (float)Math.Sqrt(2f * gravity * tune.JumpHeight);
        }

        private static void TryJump(PmoveState ps, ref PmoveCmd cmd, PmoveTuning tune)
        {
            if (!ps.OnGround) return;
            if (ps.PmType >= 8) return;
            if ((ps.PmFlags & (0x4 | 0x400 | 0x40000)) != 0) return;
            // [RE] 0x40C826：冷却载体是 ps+0xD0 时间戳（commandTime - ps+0xD0 >= 500）。
            // 没有 serverTime 的离线自测回退到旧的 JumpTimeMs 倒计时。
            if (cmd.ServerTimeMs > 0)
            {
                if (ps.CommandTimeMs > 0 && cmd.ServerTimeMs - ps.CommandTimeMs < tune.JumpCooldownMs)
                    return;
            }
            else if (ps.JumpTimeMs > 0) return;
            // [RE] 0x40C84A：0x414120(ps)==0（站姿门）。0=normal。
            if (ps.Stance != 0) return;
            if ((cmd.Buttons & 0x400) == 0) return;
            if ((ps.PrevButtons & 0x400) != 0) return;

            float g = ps.GravityInt > 0 ? ps.GravityInt : tune.Gravity;
            ps.Velocity.Z = JumpVelocityFor(g, tune);
            ps.FallStartZ = ps.Origin.Z;                       // 0x40BAA4
            ps.GroundEntityNum = 0x7FF;
            ps.PmFlags |= PmFlags.Respawned;
            // [RE] 0x40C57F-0x40C5EF：ps+0xD0=cmd.time、ps+8=0、ps+0x284=0。
            if (cmd.ServerTimeMs > 0) ps.CommandTimeMs = cmd.ServerTimeMs;
            ps.WeaponTimeMs = 0;
            ps.StanceChangeMs = 0;
            ps.JumpTimeMs = tune.JumpCooldownMs;   // 旧离线自测的镜像
            // [RE] 0x40C5D0：跳跃时 ps+0x408 += 64.0（0xDE8578），clamp ≤255。
            ps.ViewHeightCur += 64f;
            if (ps.ViewHeightCur > 255f) ps.ViewHeightCur = 255f;
        }

        private static void ApplyGravity(PmoveState ps, PmoveTuning tune, float dt)
        {
            if ((ps.PmFlags & PmFlags.NoGravity) != 0) return;   // [RE] 0x420950 的 0x800 判据
            float g = ps.GravityInt > 0 ? ps.GravityInt : tune.Gravity;
            if (ps.OnGround)
            {
                // [RE] 0x415E17：只有 pml.flags48&2 或 pm_flags&0x100 才做地面欧拉 z 积分；
                // 否则停在 StepSlideMove 的 gravityArg=0 路径（不再无条件 vz -= g*dt）。
                if ((ps.PmlFlags48 & 2) != 0 || (ps.PmFlags & 0x100) != 0)
                    ps.Velocity.Z -= g * dt;
                return;
            }
            // [RE] 0x4209CC..0x4209F2：先算 newz = vz - g*dt，再存 0.5*(vz + newz)（梯形积分）。
            float oldz = ps.Velocity.Z;
            float newz = oldz - g * dt;
            ps.Velocity.Z = 0.5f * (oldz + newz);
        }

        /// <summary>
        /// 0x421220 PM_StepSlideMove：先做一次 slide；如果这次 slide 让我们"少下落了"（撞到台阶侧面），
        /// 就尝试抬到 <see cref="PmoveTuning.StepSize"/> 高度再 slide 一次，然后把结果往下贴。
        /// 抬不上去（头顶有东西 / 贴下去比原来更低）就回退到纯 slide 的结果。
        /// 与 0x420950 PM_SlideMove 的关系：本方法调用 <see cref="SlideMoveCore"/>（即 SlideMove）。
        /// </summary>
        private static void StepSlideMove(PmoveState ps, IPmoveWorld world, PmoveTuning tune, float dt)
        {
            if (world == null)
            {
                ps.Origin = ps.Origin + ps.Velocity * dt;
                return;
            }

            // [RE] 0x421220：pml->groundPlane / groundNormal 是进入本步前缓存的值。
            bool groundPlane = ps.OnGround;
            PmVec groundNormal = ps.GroundNormal;
            PmVec startO = ps.Origin;
            PmVec startV = ps.Velocity;

            bool blocked = SlideMoveCore(ps, world, tune, dt);
            PmVec endO = ps.Origin;
            PmVec endV = ps.Velocity;

            if (!tune.EnableStepUp) return;

            // [RE] 0x4213F5/0x421415：blocked 或 (groundPlane && normal.z < 0.9) 才上探。
            if (!(blocked || (groundPlane && groundNormal.Z < 0.9f))) return;

            float stepSize = (ps.PmFlags & PmFlags.Duck) != 0 ? tune.DuckStepSize : tune.StepSize;
            float probe = stepSize + 1f;                       // 0x421436

            ps.Origin = startO;
            ps.Velocity = startV;
            PmVec upEnd = startO + new PmVec(0f, 0f, probe);
            PmTrace up;
            world.Trace(startO, upEnd, ActiveMins(ps, tune), ActiveMaxs(ps, tune), out up);
            if (up.AllSolid || up.StartSolid)
            {
                ps.Origin = endO; ps.Velocity = endV;
                return;
            }

            // 0x42145B：downMove = up.fraction*probe - 1；<1 归零（0x42147B jp）。
            float downMove = up.Fraction * probe - 1f;
            if (downMove < 1f) downMove = 0f;

            // 0x421486：downMove>=1 才抬升 probe 并重滑。
            if (downMove >= 1f)
            {
                ps.Origin = startO;
                ps.Origin.Z += probe;
                ps.Velocity = startV;
                SlideMoveCore(ps, world, tune, dt);
            }

            // 0x4214E2：非地面且 downMove==0 → 不做下探（后处理）。
            if (!groundPlane && downMove == 0f) return;

            PmVec downEnd = ps.Origin;
            downEnd.Z -= downMove;
            if (groundPlane) downEnd.Z -= 9f;                  // 0x421516 / 0xDE8A18
            PmTrace dn;
            world.Trace(ps.Origin, downEnd, ActiveMins(ps, tune), ActiveMaxs(ps, tune), out dn);

            if (dn.Fraction >= 1f)
            {
                if (downMove != 0f) ps.Origin.Z -= downMove;   // 0x421639
                return;
            }
            if (dn.StartSolid || dn.AllSolid)                   // 0x421574（trace+0x26）
            {
                ps.Origin = endO; ps.Velocity = endV;
                return;
            }
            ps.Origin = ps.Origin + (downEnd - ps.Origin) * dn.Fraction;
            ProjectVelocity(ref ps.Velocity, dn.Normal);       // 0x42161A / 0x414010
        }

        /// <summary>0x420950 PM_SlideMove（不含上台阶）。</summary>
        public static void SlideMove(PmoveState ps, IPmoveWorld world, PmoveTuning tune)
        {
            StepSlideMove(ps, world, tune, tune.MaxStepMs / 1000f);
        }

        public static void SlideMove(PmoveState ps, IPmoveWorld world, PmoveTuning tune, float dt)
        {
            StepSlideMove(ps, world, tune, dt);
        }

        /// <summary>0x413F90 PM_ClipVelocity：无 d&lt;0 门，`d -= |d|*0.001; v -= n*d`。</summary>
        public static void ClipVelocitySingle(ref PmVec v, PmVec n)
        {
            float d = PmVec.Dot(v, n);
            d -= Math.Abs(d) * 0.001f;                         // 0xDE7D50 = 0.001
            v = v - n * d;
        }

        /// <summary>
        /// 0x420950 PM_SlideMove 主体（对抗复核版）：
        /// 平面数组=groundPlane?[groundNormal, normalize(v)]:[normalize(v)]；bump≤4；平面≤8；
        /// 同平面 dot&gt;0.999 走 nudge；按 dot 升序取最小平面裁剪，剩余穿透时走交线。
        /// 不写 ps+0xC0（客户端本函数不写地面实体号）。
        /// </summary>
        private static bool SlideMoveCore(PmoveState ps, IPmoveWorld world, PmoveTuning tune, float dt)
        {
            if (world == null) { ps.Origin = ps.Origin + ps.Velocity * dt; return false; }

            PmVec[] planes = new PmVec[8];
            int numplanes = 0;
            if (ps.OnGround)
            {
                planes[numplanes++] = ps.GroundNormal;
            }
            PmVec nv = ps.Velocity;
            if (PmVec.Normalize(ref nv) > 0f && numplanes < 8)
                planes[numplanes++] = nv;                      // 0x420A5C VectorNormalize2

            bool blocked = false;
            for (int bump = 0; bump < 4; bump++)
            {
                if (PmVec.Length(ps.Velocity) < 1e-6f) break;
                PmVec start = ps.Origin;
                PmVec end = start + ps.Velocity * dt;
                PmTrace tr;
                world.Trace(start, end, ActiveMins(ps, tune), ActiveMaxs(ps, tune), out tr);

                if (tr.StartSolid || tr.AllSolid)              // trace+0x24
                {
                    ps.Velocity.Z = 0f;
                    return true;
                }
                if (tr.Fraction > 0f)
                    ps.Origin = start + (end - start) * tr.Fraction;
                if (tr.Fraction >= 1f) break;

                blocked = true;
                if (numplanes >= 8) { ps.Velocity = PmVec.Zero; return true; }

                int same = -1;
                for (int i = 0; i < numplanes; i++)
                    if (PmVec.Dot(planes[i], tr.Normal) > 0.999f) { same = i; break; }
                if (same >= 0)
                {
                    ClipVelocitySingle(ref ps.Velocity, tr.Normal);   // nudge
                    ps.Velocity = ps.Velocity + tr.Normal;
                    continue;
                }

                planes[numplanes++] = tr.Normal;

                // 0x4208A0：按 dot 升序，取最小 dot 的平面。
                int best = 0;
                float minDot = PmVec.Dot(ps.Velocity, planes[0]);
                for (int i = 1; i < numplanes; i++)
                {
                    float d = PmVec.Dot(ps.Velocity, planes[i]);
                    if (d < minDot) { minDot = d; best = i; }
                }
                if (minDot >= 0.1f) continue;                  // 0xDE7C58 = 0.1

                ClipVelocitySingle(ref ps.Velocity, planes[best]);

                // 剩余穿透平面 → 两平面交线方向。
                int j = -1;
                float worst = 0f;
                for (int i = 0; i < numplanes; i++)
                {
                    if (i == best) continue;
                    float d = PmVec.Dot(ps.Velocity, planes[i]);
                    if (d < worst) { worst = d; j = i; }
                }
                if (j >= 0)
                {
                    PmVec line = PmVec.Cross(planes[best], planes[j]);
                    if (PmVec.Normalize(ref line) > 0.01f)
                        ps.Velocity = line * PmVec.Dot(ps.Velocity, line);
                }
            }
            return blocked;
        }

        /// <summary>0x414010 PM_ProjectVelocity：把速度投影到斜面（n.z≈0 时不动）。</summary>
        public static void ProjectVelocity(ref PmVec v, PmVec n)
        {
            if (Math.Abs(n.Z) < 0.001f) return;
            float d = -(v.X * n.X + v.Y * n.Y) / n.Z;
            v = new PmVec(v.X, v.Y, d);
        }


        private static void UpdateGround(PmoveState ps, IPmoveWorld world, PmoveTuning tune)
        {
            if (world == null) return;
            PmVec probe = ps.Origin;
            probe.Z -= 1f;
            PmTrace tr;
            if (world.Trace(ps.Origin, probe, ActiveMins(ps, tune), ActiveMaxs(ps, tune), out tr) && tr.Fraction < 1f && tr.Normal.Z > 0.7f)
            {
                ps.GroundEntityNum = 0;
                ps.GroundNormal = tr.Normal;
                if (ps.Velocity.Z < 0f) ps.Velocity.Z = 0f;
            }
        }

        // ------------------------------------------------ 姿态 / ADS / 计时器

        /// <summary>
        /// 0x423060 PM_UpdateViewHeight（VIEWHEIGHT_CLOSURE §5 逐字节）：
        /// 写 ps+0x408（[0,255] 标量），ps+0x414 只在提交时清 0。
        /// 稳态是线性斜率：静止/ADS → 下降 base·dt·255；移动或空中 → 上升 acc·dt·255。
        /// 武器表 +0x950..+0x97C：站/蹲/趴两对区间、base、raise、bob、蹲/趴缩放。
        /// 未接：0x42B6A0 强置 255、0x426AB0 加 w96C·255（触发条件 UNKNOWN）。
        /// </summary>
        public static void UpdateStance(PmoveState ps, PmoveTuning tune, float dt, sbyte fwd = 0, sbyte right = 0)
        {
            float[] w = ps.ViewH;
            if (w == null || w.Length < 12) return;

            bool airborne = ps.GroundEntityNum == 0x7FF && ps.PmType != PmTypes.Dead;
            float frac = 1f;
            float baseStep;
            bool fast = w[6] == 0f;   // w968==0 → FAST（mC=1，无 dt）

            if (fast)
            {
                baseStep = 0f;
            }
            else
            {
                float target = ps.ViewHeightBase;
                if (airborne)
                {
                    baseStep = 0.5f * w[6];                     // 0xDE7B70 = 0.5
                    frac = SafeDiv(target - w[0], w[3] - w[0]); // stand 对
                }
                else if ((ps.StatusBits & 0x8) != 0)            // PRONE
                {
                    baseStep = w[6] * w[11];                    // ×0x97C
                    frac = SafeDiv(target - w[2], w[5] - w[2]);
                }
                else if ((ps.StatusBits & 0x4) != 0)            // CROUCH
                {
                    baseStep = w[6] * w[10];                    // ×0x978
                    frac = SafeDiv(target - w[1], w[4] - w[1]);
                }
                else                                            // STAND
                {
                    baseStep = w[6];
                    frac = SafeDiv(target - w[0], w[3] - w[0]);
                }
            }

            float mC = fast ? 1f
                      : (ps.StanceTransition == 1 ? SafeDiv(baseStep * dt, frac) : baseStep * dt);

            float acc = 0f;
            if (ps.StanceTransition != 1 && ps.AdsFraction != 1f)   // ADS==1 跳过 bob
            {
                // w970（转向 bob）在 1,145/1,145 个 asset 里恒 0 ⇒ 分支不执行。
                if (w[9] != 0f && (fwd != 0 || right != 0))         // 0x974 移动 bob
                {
                    float v2 = ps.Velocity.X * ps.Velocity.X + ps.Velocity.Y * ps.Velocity.Y;
                    if (v2 > 121f)                                  // 0xDE8778
                    {
                        float sp = ps.SpeedInt > 0 ? ps.SpeedInt : tune.BaseSpeed;
                        if (sp > 0f) acc += (float)Math.Sqrt(v2) * w[9] / sp;
                    }
                }
            }
            if (airborne) acc += 2.56f;                             // 1.28 + 1.28

            float stepv = acc * dt;
            float newH = stepv > 0f ? ps.ViewHeightCur + stepv * 255f
                                    : ps.ViewHeightCur - mC * 255f; // 0xDE7EF0 = 255.0d
            if (ps.StanceTransition == 1)
            {
                float y = newH * frac;
                if (y < 255f) { newH = y; ps.StanceTransition = 0; } // 0x423327..33F
            }
            if (newH < 0f) newH = 0f;
            if (newH > 255f) newH = 255f;
            ps.ViewHeightCur = newH;
        }

        private static float SafeDiv(float a, float b)
        {
            // 客户端不特判 frac 的 0/NaN；这里保留 IEEE 语义（clamp 会吸收）。
            if (b == 0f) return a == 0f ? float.NaN : (a > 0f ? float.PositiveInfinity : float.NegativeInfinity);
            return a / b;
        }

        /// <summary>
        /// 0x422A90 PM_UpdateAimDownSightFraction（每 tick 只调用一次）。
        /// 客户端有两条速率路径：
        ///  · status&amp;0xC00 != 0 → 1/([0x1975B6C]+0xC)（dvar，运行时值未取）；
        ///  · 否则 weaponDef+0xD08（进入）/ +0xD0C（退出），单位"每毫秒"，
        ///    Δ = rate * frametimeMS（0x422B52）。
        /// 原实现的固定 6/s 是 HYP，已废弃。
        /// </summary>
        public static void UpdateAdsFraction(PmoveState ps, PmoveTuning tune, float dt)
        {
            bool wanted = (ps.PmFlags & PmFlags.AimDownSights) != 0;

            // 0x422B5F-0x422B7A：武器状态 {0xD,0xE,0xF} 直接返回。
            if (ps.WeaponState == 0xD || ps.WeaponState == 0xE || ps.WeaponState == 0xF)
                return;

            // 0x422C38/0x422C4A：已经在目标值 0/1 时不做无意义积分（无过冲）。
            if (wanted && ps.AdsFraction >= 1f) { ps.AdsZeroField = 0f; return; }
            if (!wanted && ps.AdsFraction <= 0f) { ps.AdsZeroField = 0f; return; }

            float rate;
            if ((ps.StatusBits & 0xC00) != 0)
            {
                rate = tune.AdsRateStatusPerMs;
            }
            else
            {
                rate = wanted ? ps.AdsRateInPerMs : ps.AdsRateOutPerMs;
                if (rate <= 0f) rate = tune.AdsRateFallbackPerMs;
            }

            float frametimeMs = dt * 1000f;
            if (rate > 0f)
            {
                float delta = rate * frametimeMs;
                if (wanted) ps.AdsFraction += delta;
                else ps.AdsFraction -= delta;
                if (ps.AdsFraction < 0f) ps.AdsFraction = 0f;
                if (ps.AdsFraction > 1f) ps.AdsFraction = 1f;
            }
            // 0x422B43：ps+0x40C 每 tick 无条件清 0。
            ps.AdsZeroField = 0f;
        }

        /// <summary>
        /// 0x41B000（旧称 PM_CheckSprint）：按反解，置位 pm_flags 0x40 的条件是
        /// pm_type&lt;8、无 flags&amp;1、**flags&amp;0x10（ADS）**、status&amp;0xC00==0、
        /// weaponState∉{8..12}。因此它是"瞄准移动减速"位，不是冲刺。
        /// 未实现的一条：[pm+8]&amp;0x800（该对象字段语义未定），作为已知缺口记录。
        /// </summary>
        public static void UpdateAdsMoveSlow(PmoveState ps, uint buttons = 0u)
        {
            ps.PmFlags &= ~PmFlags.AdsMoveSlow;
            bool can = ps.PmType < 8
                       && (ps.PmFlags & 0x1) == 0
                       && (buttons & 0x800u) != 0            // [RE] 0x41B014：cmd.buttons&0x800
                       && (ps.PmFlags & PmFlags.AimDownSights) != 0
                       && (ps.StatusBits & 0xC00) == 0
                       && ps.WeaponState != 8 && ps.WeaponState != 9 && ps.WeaponState != 10
                       && ps.WeaponState != 11 && ps.WeaponState != 12;
            if (can) ps.PmFlags |= PmFlags.AdsMoveSlow;
        }

        /// <summary>兼容旧调用名（语义见 <see cref="UpdateAdsMoveSlow"/>）。</summary>
        public static void UpdateSprint(PmoveState ps, ref PmoveCmd cmd)
        {
            UpdateAdsMoveSlow(ps, cmd.Buttons);
        }

        /// <summary>0x419660 PM_DropTimers：三个毫秒计时器递减；清 0x2000/0xDE7F 位。</summary>
        public static void DropTimers(PmoveState ps, PmoveTuning tune)
        {
            DropTimers(ps, tune, tune.MaxStepMs / 1000f);
        }

        public static void DropTimers(PmoveState ps, PmoveTuning tune, float dt)
        {
            int elapsed = (int)(dt * 1000f);
            // [RE] 0x419660：递减 ps+0xD8 / ps+0xE0（毫秒倒计时）。
            if (ps.TimerA > 0) { ps.TimerA -= elapsed; if (ps.TimerA < 0) ps.TimerA = 0; }
            if (ps.TimerB > 0) { ps.TimerB -= elapsed; if (ps.TimerB < 0) ps.TimerB = 0; }
            // ps+8 到期且 pm_flags&0x2000：清 0x2000|0x100|0x80，pm+0xD4=0，ps+8=0。
            if (ps.WeaponTimeMs > 0)
            {
                ps.WeaponTimeMs -= elapsed;
                if (ps.WeaponTimeMs <= 0)
                {
                    ps.WeaponTimeMs = 0;
                    ps.JumpTimeMs = 0;
                    ps.PmFlags &= ~0x2000 & ~0x100 & ~0x80;
                }
            }
            // 旧离线自测镜像：没有 ps+8 时仍让 JumpTimeMs 递减，便于连续跳测试。
            if (ps.JumpTimeMs > 0 && ps.WeaponTimeMs == 0)
            {
                ps.JumpTimeMs -= elapsed;
                if (ps.JumpTimeMs < 0) ps.JumpTimeMs = 0;
                if (ps.JumpTimeMs == 0 && (ps.PmFlags & PmFlags.Respawned) != 0 && ps.OnGround)
                    ps.PmFlags &= ~PmFlags.Respawned;
            }
        }

        // ------------------------------------------------ 每 tick 步骤（缺失步骤补全）

        /// <summary>
        /// 0x41C9C0：cmd 前后帧 fwd/right 幅值的边沿检测。
        /// x87 极性（§2.3）：changed ⇔ |curF| &gt; |oldF| ∨ |curR| &gt; |oldR|。
        /// 注意与旧文档（TICK_STEPS §4.3）相反 —— 幅值**变大**才算 changed。
        /// </summary>
        public static void UpdateCmdEdge(PmoveState ps, ref PmoveCmd cmd)
        {
            int f = ps.PmFlags;
            if ((f & 0x1) == 0) { ps.PmFlags = f & ~PmFlags.AimMoveLock; return; }  // 0x41CB2A

            int x = ps.WeaponAimClass92C;
            if (x != 0 && x != 3 && ps.AdsFraction > 0f)                            // 0x41C9FF
            { ps.PmFlags = f & ~PmFlags.AimMoveLock; return; }

            bool changed = Math.Abs((int)cmd.Forward) > Math.Abs((int)ps.PrevForward)
                        || Math.Abs((int)cmd.Right) > Math.Abs((int)ps.PrevRight);
            if (changed)
            {
                // 0x41CA82：武器空闲才清锁并发事件 0x18。
                if (WeaponIdle422FA0(ps))
                {
                    ps.PmFlags &= ~PmFlags.AimMoveLock;
                    ExitAds(ps);
                }
                return;
            }

            // steady 0x41CAA3：客户端查主/副两个武器槽状态；服务器只有单槽（副槽由 Equipment 管）。
            if ((ps.PmFlags & PmFlags.AimDownSights) != 0) return;
            if (WeaponStateIdle41BD60(ps.WeaponState))
                ps.PmFlags &= ~PmFlags.AimMoveLock;
        }

        /// <summary>
        /// 0x41AA90 的普通分支 + callee 0x419A20：cmd 16-bit 角 → 度，按 ±35/45（改装）或 ±85 钳 pitch。
        /// 只写 ps+0x160/164/168；**不碰** ps+0x40C（那是 ADS 清零字段，不是视角）。
        /// pm_type≥8 的 x8764 换算量纲不自洽（ps+0x1A8 [UNKNOWN]），这里只做普通分支。
        /// </summary>
        public static void UpdateViewAngles(PmoveState ps, ref PmoveCmd cmd, bool modifiedClamp = false)
        {
            if (ps.PmType == PmTypes.PlayerAlt) return;            // 0x41AAB7
            if (ps.PmType >= 8) return;                            // [UNKNOWN] ps+0x1A8 缓存
            if ((ps.PmFlags & 0x80000) != 0) return;               // 0x41AB10
            if ((cmd.Buttons & 0x200000u) != 0) return;            // 0x41AB1D

            float clampA = modifiedClamp ? 35f : 85f;              // 0xDE7F58 / 0xE6ADA4
            float clampB = modifiedClamp ? 45f : 85f;              // 0xDE8148
            const float unit = 360f / 65536f;                      // 0xDE7E58

            float pitch = Norm180(cmd.Pitch * unit);
            float yaw = Norm180(cmd.Yaw * unit);

            // deadish = (pm_type∈{1,9} && ps[0x28]&1)：ps+0x28 位不在本结构，只按 pm_type 判。
            bool deadish = ps.PmType == PmTypes.Dead || ps.PmType == PmTypes.DeadAlt;
            if (!deadish)
            {
                if (pitch > clampA) pitch = clampA;
                if (pitch < -clampB) pitch = -clampB;
            }
            ps.ViewPitchDeg = pitch;
            ps.ViewYawDeg = yaw;
            ps.ViewRollDeg = 0f;   // cmd.angles[2] 未进 PmoveCmd；服务器恒 0
        }

        private static float Norm180(float deg)
        {
            // 0x7664C0 等价：折到 (-180, 180]
            while (deg > 180f) deg -= 360f;
            while (deg <= -180f) deg += 360f;
            return deg;
        }

        /// <summary>
        /// 0x417D10：每 tick 重算 pmove trace 包围盒。pm_type 5 强制 (0,0,4)/(8,8,12)，
        /// 清 pm_flags&amp;3、吃 buttons&amp;0x100（事件 0x0C）、Stance/ViewZOffset 归零；
        /// 其余类型用调参盒（客户端是 {0,0,35}/{15,15,35} + ps+0xAC 缩放）。
        /// </summary>
        public static void UpdatePlayerBounds(PmoveState ps, ref PmoveCmd cmd, PmoveTuning tune)
        {
            if (ps.PmType == PmTypes.Prone)
            {
                ps.HasBounds = true;
                ps.BoundsMins = new PmVec(0f, 0f, 4f);    // 0xDB0DB4 = 4
                ps.BoundsMaxs = new PmVec(8f, 8f, 12f);   // 0xDADA68 = 8, 0xDAA3C4 = 12
                ps.PmFlags &= ~3;                         // 0x417D7A
                if ((cmd.Buttons & 0x100u) != 0)
                {
                    cmd.Buttons &= ~0x100u;
                    ps.EmitEvent(0x0C, 0);                // 0x417D99
                }
                ps.Stance = 0;                            // 0x417DBD
                ps.ViewZOffset = 0f;                      // 0x417DC3
                return;
            }
            ps.HasBounds = false;
            ps.BoundsMins = tune.Mins;
            ps.BoundsMaxs = tune.Maxs;
        }

        private static PmVec ActiveMins(PmoveState ps, PmoveTuning tune)
        { return ps.HasBounds ? ps.BoundsMins : tune.Mins; }

        private static PmVec ActiveMaxs(PmoveState ps, PmoveTuning tune)
        { return ps.HasBounds ? ps.BoundsMaxs : tune.Maxs; }

        /// <summary>0x422070：事件环 type=0x18 + 清 pm_flags&amp;0x10。</summary>
        private static void ExitAds(PmoveState ps)
        {
            ps.EmitEvent(0x18, 0);
            ps.PmFlags &= ~PmFlags.AimDownSights;
        }

        /// <summary>
        /// 0x422FA0 的近似：state∈{6,0xD..0x15,0x1D,0x1E} → 非空闲，其余空闲。
        /// 客户端的 alt 槽与 0x4293E0 分支未接（[HYP]）。
        /// </summary>
        private static bool WeaponIdle422FA0(PmoveState ps)
        {
            int st = ps.WeaponState;
            if (st == 6) return false;
            if (st >= 0x0D && st <= 0x15) return false;
            if (st == 0x1D || st == 0x1E) return false;
            return true;
        }

        /// <summary>0x41BD60：state∈{0,1,2,3,4,5,8} → 1。</summary>
        private static bool WeaponStateIdle41BD60(int state)
        {
            return state <= 5 || state == 8;
        }

        /// <summary>
        /// 0x421C60 canUse（wave2 复核版）：
        ///   ps+0x418==1 且 status&amp;0xC00==0 → false；
        ///   pm_type 2/3/5/6/8/9 → false（4/7 与 0/1 走武器路径）；
        ///   status&amp;0xC00 → true（dvar 非零安全默认）；
        ///   ps+0x10 混淆 bit12 取 1（[HYP]，普通持枪可 ADS）；
        ///   weaponState 黑名单 + ps+0x400 bit5；wdef+0xEDE/0xED6/0x4287A0 未接（默认放行）。
        /// </summary>
        private static bool CanUseWeapon(PmoveState ps)
        {
            if (ps.Status418 == 1 && (ps.StatusBits & 0xC00) == 0) return false;

            int t = ps.PmType;
            if (t == 2 || t == 3 || t == 5 || t == 6 || t == 8 || t == 9) return false;

            if ((ps.StatusBits & 0xC00) != 0) return true;

            int st = ps.WeaponState;
            if (st >= 1 && st <= 5) return false;
            if (st >= 0x0D && st <= 0x15) return false;
            if (st >= 0x1D && st <= 0x21) return false;
            if ((ps.Flags400 & 0x20) != 0) return false;
            return true;
        }

        // ------------------------------------------------ 0x414560 姿态/lean 过渡状态机

        /// <summary>0x414560：五字段（ps+0x284/288/290/28C/294）状态机；[HYP] 能力位缺省按 0。</summary>
        public static void UpdateStanceState(PmoveState ps, ref PmoveCmd cmd, IPmoveWorld world)
        {
            if (ps.StanceChangeMs != 0 && (cmd.Buttons & 2u) == 0) ps.StanceChangeMs = 0;
            int t = ps.PmType;
            if (t != 0 && t != 1)
            {
                if ((ps.PmFlags & 0x4000) == 0) return;
                ps.St288Pending = 0;
                ps.St290SavedTick = cmd.ServerTimeMs;
                ps.PmFlags &= ~0x4000;
                if ((cmd.Buttons & 2u) != 0) ps.StanceChangeMs = 1;
                return;
            }

            if ((ps.PmFlags & 0x4000) != 0)   // ---- 转换中 ----
            {
                bool bl = ((ps.Ability594 >> 15) & 1) != 0;
                int f = StancePermit(ps);
                bool cl = f == 0 || bl;
                if ((ps.PmFlags & 0x20000) != 0)
                {
                    ps.St288Pending = 0;
                    ps.St290SavedTick = cmd.ServerTimeMs;
                    ps.PmFlags &= ~0x4000;
                    if ((cmd.Buttons & 2u) != 0) ps.StanceChangeMs = 1;
                    return;
                }
                if (!cl && cmd.ServerTimeMs - ps.St28CBeginTick >= ps.St294Duration)
                {
                    CommitStanceTransition(ps, ref cmd);
                    ps.St288Pending = 1;
                    return;
                }
                if (StanceShouldCommit(ps, cmd.Buttons, cmd.Forward))
                {
                    CommitStanceTransition(ps, ref cmd);
                    return;
                }
                if (bl) return;
                if ((ps.PrevButtons & 2u) != 0) return;
                if ((cmd.Buttons & 2u) == 0) return;
                CommitStanceTransition(ps, ref cmd);
                return;
            }

            // ---- 未转换 ----
            if (ps.St288Pending != 0)
            {
                if (cmd.ServerTimeMs - ps.St290SavedTick < 0) return;   // dt<0 守卫
            }
            bool cl2 = (cmd.Buttons & 2u) != 0
                       && (ps.PmFlags & 0x20000) == 0
                       && ps.StanceChangeMs == 0;
            bool bl2 = ((ps.Ability594 >> 15) & 1) != 0;
            // ★复核极性：cl 几乎总是必需；唯一免 cl 的旁路如下。
            bool bypassCl = bl2 && (ps.PmFlags & 3) == 0 && ps.GroundEntityNum != 0x7FF;
            if (!bypassCl && !cl2) return;
            if (StanceBlockStart(ps, cmd.Buttons, cmd.Forward)) return;
            if (!StanceClearanceOK(ps, world)) return;
            if (IsDeployedWeaponPred(ps)) return;
            int dur = ComputeStanceDuration(ps, cmd.ServerTimeMs);
            if ((float)dur <= 1000f) return;                       // ★dur<=1000 才 return
            BeginStanceTransition(ps, ref cmd, dur);
        }

        /// <summary>0x412E60：基础时长（weaponDef+0x910 缩放）；0 = 禁用。</summary>
        public static int StancePermit(PmoveState ps)
        {
            float x = 4f;                                          // 0xDB0DB4
            // Ability590 bit31 的 ps+0x5A8 随机表未建模，按默认 4.0。
            if (((ps.Ability594 >> 15) & 1) != 0) return 0;
            x = x * 1000f * ps.WeaponStanceMul910;
            return (int)Math.Floor(x + 0.5f);                      // fistp 取整
        }

        /// <summary>0x414190：目标/剩余时长；[HYP] bit30 随机表按 0。</summary>
        public static int ComputeStanceDuration(PmoveState ps, int now)
        {
            int F = StancePermit(ps);
            if (F == 0) return 0x3FFF;
            int begin = ps.St28CBeginTick, dur = ps.St294Duration, saved = ps.St290SavedTick, rem;
            if (begin == 0) rem = F;
            else if (begin > saved) rem = dur - now + begin;
            else rem = dur - 2 * saved + begin + now;
            if (rem < 0) rem = 0;
            return F < rem ? F : rem;
        }

        /// <summary>0x414310：开始过渡。</summary>
        public static void BeginStanceTransition(PmoveState ps, ref PmoveCmd cmd, int dur)
        {
            ps.St294Duration = dur;
            ps.St28CBeginTick = cmd.ServerTimeMs;
            ps.PmFlags |= 0x4000;
            if ((ps.LegacyE4 & 0x3FF) != 0)
            {
                int v = (((ps.LegacyE4 >> 10) & 3) + 1) & 3;
                ps.LegacyE4 = v << 10;
                ps.LegacyEC = cmd.ServerTimeMs + 0x32;
            }
        }

        /// <summary>0x414370：提交过渡（清 0x4000）；蹲键仍按住则 St284=1。</summary>
        public static void CommitStanceTransition(PmoveState ps, ref PmoveCmd cmd)
        {
            ps.St288Pending = 0;
            ps.St290SavedTick = cmd.ServerTimeMs;
            ps.PmFlags &= ~0x4000;
            if ((cmd.Buttons & 2u) != 0) ps.StanceChangeMs = 1;
        }

        /// <summary>0x4143A0：非 0 = 阻止开始过渡。</summary>
        public static bool StanceBlockStart(PmoveState ps, uint buttons, sbyte forward)
        {
            int flags = ps.PmFlags;
            if ((flags & 0x8) != 0) return true;
            if (forward <= 0x69) return true;
            if ((buttons & 0x1CC35u) != 0) return true;
            if (Math.Abs(ps.Lean) > 0f) return true;
            if ((flags & 0x801C) != 0) return true;
            if ((flags & 0x2000) != 0 && ps.WeaponTimeMs == 0) return false;
            int ws = ps.WeaponState;
            if (ws == 0xD || ws == 0xE || ws == 0xF) return true;
            if (ws < 0x10) return false;
            if (ws <= 0x15) return true;
            return false;
        }

        /// <summary>0x414430：非 0 = 立即提交。</summary>
        public static bool StanceShouldCommit(PmoveState ps, uint buttons, sbyte forward)
        {
            if ((ps.PmFlags & 0x8018) != 0) return true;
            if (forward <= 0x69) return true;
            if ((buttons & 0x1CF05u) != 0) return true;
            if ((buttons & 0x30u) != 0 && ((ps.Ability598 >> 11) & 1) == 0) return true;
            if (Math.Abs(ps.Lean) > 0f) return true;
            int ws = ps.WeaponState;
            if (ws == 0xD || ws == 0xE || ws == 0xF) return true;
            if (ws >= 0x10 && ws <= 0x15) return true;
            if (ws == 0x1D || ws == 0x1E) return true;
            return false;
        }

        /// <summary>0x4144E0：原点净空 trace；fn[0] 丢弃 box ⇒ 点 trace。</summary>
        public static bool StanceClearanceOK(PmoveState ps, IPmoveWorld world)
        {
            if ((ps.PmFlags & 3) == 0) return true;
            if (world == null) return true;                        // 无碰撞世界的占位
            PmTrace tr;
            PmVec z = PmVec.Zero;
            world.Trace(ps.Origin, ps.Origin, z, z, out tr);
            return !(tr.StartSolid || tr.AllSolid);
        }

        /// <summary>0x421DE0 里与移动相关的标志部分（§6.3）：0x10 AIM / 0x210 AIM+锁。</summary>
        public static void UpdateWeaponFlags(PmoveState ps, ref PmoveCmd cmd)
        {
            // 0x421E0A：无条件清 0x10。
            ps.PmFlags &= ~PmFlags.AimDownSights;

            bool canUse = CanUseWeapon(ps);
            bool aimReq = (cmd.Buttons & 0x800u) != 0;      // 0x421E19

            // 0x421E50：state6 && !(pm_flags&1) && buttons&0x100 → 取消 ADS
            if (ps.WeaponState == 6 && (ps.PmFlags & PmFlags.Duck) == 0 && (cmd.Buttons & 0x100u) != 0)
                ExitAds(ps);

            // 0x421E77 bit29：一次点击取消
            if ((cmd.Buttons & 0x20000000u) != 0)
            {
                bool cl = (cmd.Buttons & 2u) != 0 && (ps.PrevButtons & 2u) == 0;
                bool al = ps.WeaponAimClass92C != 0 && ps.WeaponAimClass92C != 3 && ps.AdsFraction > 0f;
                if (cl && !al)   // F_432960 未接，按真处理
                {
                    if (!CanUseWeapon(ps) || ps.AdsFraction == 0f)   // 0x412FE0 近似
                    { ExitAds(ps); canUse = false; }
                }
            }

            // 0x421F05 bit25：强制取消 + 事件 0x18
            if ((cmd.Buttons & 0x2000000u) != 0)
            {
                ExitAds(ps);
                canUse = false;
            }

            if (!(aimReq && canUse)) return;

            // ---- (A) 槽 0x22 复位：服务器无 ps+0x2BC 武器槽数组，跳过（Equipment 侧自行维护）----

            // ---- (B) 0x10 / 0x210 ----
            uint f = (uint)ps.PmFlags;
            if ((f & 1u) == 0u)
            {
                f |= PmFlags.AimDownSights;                 // L10 0x422006
            }
            else
            {
                int x = ps.WeaponAimClass92C;
                if ((x != 0 && x != 3) && ps.AdsFraction > 0f)
                {
                    f |= PmFlags.AimDownSights;             // L10
                }
                else if (!((ps.PrevButtons & 0x800u) != 0 &&
                           (cmd.Forward != 0 || cmd.Right != 0)))
                {
                    f |= PmFlags.AimDownSights | PmFlags.AimMoveLock;   // 0x421FFE
                }
                // else：保持入口已清的 0x10；不新置 0x200
            }
            ps.PmFlags = (int)f;
        }
    }
}
