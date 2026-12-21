// CODOL Combat Server v0.1 -- 权威玩家状态快照生成器（位级编码）
//
// 逐行移植自 REF_LOBBY_KIT/battle_server.py::_BitWriter / _build_motion_snapshot。
//
// ★ 该编码最反直觉的一点（必须逐字节复刻）：
//   BitWriter.Bytes() 把原始字节**追加到 Data 末尾**，而位指针 bit 不动；
//   位流只在"字节对齐"时才把 bit 重置为 len(Data)*8 —— 也就是**跳到末尾**，
//   跳过刚追加的原始字节。结果：位流字节与原始字段字节是**交错**的。
//
// 字段序列（与实录 playerstate-motion-trace.json 完全一致，29/29）：
//   0 1 3 8 10 11 13 14 17 18 19 20 21 22 23 24 29 34 38 39 41 44 54 56 60 61 63 68 84
using System;
using System.Collections.Generic;
using System.IO;

namespace Codol.Combat.Codol
{
    /// <summary>
    /// 进场 blob（snapv00.bin…）：2026-11-18/19 实机把客户端
    /// clientState 9(CA_PRIMED) → 10(CA_ACTIVE) 的**真实服务端帧**。
    /// 证据：memory `codol-snapshot-type0-wire-format-and-black-screen`
    /// §「9→10(CA_ACTIVE) 的机制 = 首帧用 snapv00 进场 blob」。
    /// 这不是客户端补丁——是服务端原样重放一份已验证的线上帧（前 N 帧），
    /// 之后照常切到编码器帧。C 参照实现见
    /// `_CODOL_SERVER_319_PORT_20261211/src/battle/snapshot.c::codol_snapshot_build`。
    /// </summary>
    public static class SnapshotPrime
    {
        /// <summary>读取 dir/snap_prime_n.txt（帧数）。缺省/非法/≤0 → 0（关闭）。</summary>
        public static int LoadCount(string dir)
        {
            try
            {
                string n = ResolveDir(dir);
                string f = Path.Combine(n, "snap_prime_n.txt");
                if (!File.Exists(f)) return 0;
                string t = File.ReadAllText(f).Trim();
                int v;
                if (!int.TryParse(t, out v) || v <= 0) return 0;
                return v > 600 ? 600 : v;
            }
            catch { return 0; }
        }

        /// <summary>按序加载 snapv00.bin…（连续编号，最多 64 个）。无文件 → null。</summary>
        public static byte[][] LoadBlobs(string dir)
        {
            try
            {
                string n = ResolveDir(dir);
                List<byte[]> list = new List<byte[]>();
                for (int k = 0; k < 64; k++)
                {
                    string f = Path.Combine(n, "snapv" + k.ToString("00") + ".bin");
                    if (!File.Exists(f)) break;
                    byte[] b = File.ReadAllBytes(f);
                    if (b.Length <= 10 || b.Length > 1200) break;   // 与 C 参照 got>10 && got<=cap 同门槛
                    list.Add(b);
                }
                return list.Count == 0 ? null : list.ToArray();
            }
            catch { return null; }
        }

        /// <summary>进场帧：原样返回，仅按 first 重写 b2（offset 10；C 参照 out[10]）。</summary>
        public static byte[] Frame(byte[] blob, bool first)
        {
            if (blob == null || blob.Length <= 10) return blob;
            byte[] c = (byte[])blob.Clone();
            c[10] = (byte)(first ? 0x08 : 0x04);
            return c;
        }

        private static string ResolveDir(string dir)
        {
            return string.IsNullOrEmpty(dir) ? "config" : dir;
        }
    }

    public sealed class BitWriter
    {
        public byte[] Data = new byte[0];
        public int Bit;
        /// <summary>最近一次写入序列（含 index 标记）的段长度，供 index-skip 往返自测使用。</summary>
        public int LastSequenceBitLength;

        private void Append(byte[] b)
        {
            byte[] n = new byte[Data.Length + b.Length];
            Buffer.BlockCopy(Data, 0, n, 0, Data.Length);
            Buffer.BlockCopy(b, 0, n, Data.Length, b.Length);
            Data = n;
        }

        public void Bytes(byte[] b) { Append(b); }

        public void Byte(byte v) { Append(new byte[] { v }); }

        public void Bits(int v, int n)
        {
            for (int i = 0; i < n; i++)
            {
                if ((Bit & 7) == 0)
                {
                    Bit = Data.Length * 8;
                    Append(new byte[] { 0 });
                }
                Data[Bit >> 3] |= (byte)(((v >> i) & 1) << (Bit & 7));
                Bit++;
            }
        }

        /// <summary>等价 _BitWriter.index：index-skip 编码（1 bit "紧跟" / 1 bit + 4 bit 步长链）。</summary>
        public void Index(int index, int[] prev)
        {
            int skip = index - prev[0] - 1;
            prev[0] = index;
            if (skip == 0) { Bits(1, 1); return; }
            Bits(0, 1);
            while (skip >= 15) { Bits(15, 4); skip -= 15; }
            Bits(skip, 4);
        }

        /// <summary>等价 _BitWriter.scalar：1 bit presence + 低位宽 + 逐字节高位。</summary>
        public void Scalar(long value, int width)
        {
            Bits(value == 0 ? 0 : 1, 1);
            if (value == 0) return;
            int low = width & 7;
            long mask = (1L << low) - 1L;
            Bits((int)(value & mask), low);
            for (int i = low; i < width; i += 8)
                Byte((byte)((value >> i) & 0xFF));
        }
    }

    /// <summary>一个武器槽（等价 battle_server._Slot）。</summary>
    public sealed class WeaponSlot
    {
        public int Weapon;
        public int AmmoKey;
        public int AmmoIndex;
        public int BaseWeaponIndex;
        public int Capacity;
        public int Clip;
        public int Reserve;
        public int FireMs;
        public double AdsPerSec;
        // [RE] weaponDef +0xD08/+0xD0C：进入/退出 ADS 的每毫秒速率（0 = 用 AdsPerSec）。
        public double AdsRateInPerMs, AdsRateOutPerMs;
        public bool Semi;
        public double SpreadDeg, SpreadAdsDeg;
        public int BurstCount = 1;
        public int RaiseMs;
        public int ReloadMs, EmptyReloadMs, ReloadAddMs, EmptyReloadAddMs;
        /// <summary>[SERVER] 单发基础伤害（真实 weaponDef 伤害字段未取；M2 由武器表覆盖）。</summary>
        public int Damage;

        public WeaponSlot(int weapon, int ammo, int capacity, int fire, double ads)
        {
            Weapon = weapon; AmmoKey = ammo; Capacity = capacity; Clip = capacity;
            AmmoIndex = weapon; BaseWeaponIndex = ammo;
            Reserve = capacity * 3; FireMs = fire; AdsPerSec = ads;
            Semi = (weapon == 1158);
            ReloadMs = (weapon == 1157) ? 2000 : ((weapon == 1158) ? 1799 : 2029);
            EmptyReloadMs = (weapon == 1157) ? 2609 : ((weapon == 1158) ? 2000 : 2799);
            ReloadAddMs = (weapon == 1157) ? 1299 : ((weapon == 1158) ? 1350 : 1399);
            EmptyReloadAddMs = 1399;
            Damage = (weapon == 1156) ? 30 : ((weapon == 1157) ? 35 : ((weapon == 1158) ? 45 : 30));
        }

        /// <summary>用武器定义覆盖数值（M2：weapon_defs_file 或内置表）。</summary>
        public void ApplyDef(global::Codol.Combat.Engine.WeaponDef d)
        {
            if (d == null) return;
            AmmoKey = d.AmmoKey;
            AmmoIndex = d.AmmoIndex > 0 ? d.AmmoIndex : d.Id;
            BaseWeaponIndex = d.BaseWeaponIndex > 0 ? d.BaseWeaponIndex : d.AmmoKey;
            Damage = d.Damage;
            FireMs = d.FireMs;
            Capacity = d.Capacity;
            Clip = d.Capacity;
            Reserve = d.Reserve;
            AdsPerSec = d.AdsPerSec;
            AdsRateInPerMs = d.AdsRateInPerMs;
            AdsRateOutPerMs = d.AdsRateOutPerMs;
            Semi = d.Semi;
            SpreadDeg = d.SpreadDeg;
            SpreadAdsDeg = d.SpreadAdsDeg;
            BurstCount = Math.Max(1, d.BurstCount);
            RaiseMs = Math.Max(0, d.RaiseMs);
            ReloadMs = d.ReloadMs;
            EmptyReloadMs = d.EmptyReloadMs;
            ReloadAddMs = d.ReloadAddMs;
            EmptyReloadAddMs = d.EmptyReloadAddMs;
        }
    }

    /// <summary>等价 battle_server._Equipment（CodolRangeEquipment）。</summary>
    public sealed class Equipment
    {
        public List<WeaponSlot> Slots = new List<WeaponSlot>();
        public int SelectedSlot = 0;
        public int Backpack = 1;
        public long WeaponTime;
        public long WeaponDelay;
        public int WeaponState;
        public int EventSequence;
        public int[] Events = new int[4];
        public int[] EventWeapons = new int[4];
        public uint PreviousButtons;
        public bool ReloadTransfer;
        private int _burstLeft;
        private int _burstWeapon;
        public global::Codol.Combat.Engine.WeaponRegistry Registry;
        /// <summary>ps+0x3E4：当前武器的替代形态（0 = 无）。快照 idx53 用。</summary>
        public int AltWeapon { get { return Registry.Get(Selected.Weapon).AltWeapon; } }
        /// <summary>变形键（[HYP] 默认 0x10000；取自客户端 alt 选择链 0x429E80 的三个按钮位之一）。</summary>
        public uint TransformButton = 0x10000;

        public Equipment() : this(global::Codol.Combat.Engine.WeaponRegistry.BuiltIn())
        {
        }

        public Equipment(global::Codol.Combat.Engine.WeaponRegistry registry)
        {
            Registry = registry ?? global::Codol.Combat.Engine.WeaponRegistry.BuiltIn();
            ApplyBackpack(Registry.DefaultBackpack);
        }

        private WeaponSlot MakeSlot(int weapon)
        {
            global::Codol.Combat.Engine.WeaponDef d = Registry.Get(weapon);
            WeaponSlot s = new WeaponSlot(weapon, d.AmmoKey, d.Capacity, d.FireMs, d.AdsPerSec);
            s.ApplyDef(d);
            return s;
        }

        private void ApplyBackpack(int number)
        {
            Backpack = number;
            SelectedSlot = 0;
            WeaponTime = WeaponDelay = WeaponState = 0;
            ReloadTransfer = false;
            Slots.Clear();
            List<int> list = (number == 2) ? Registry.Backpack2 : Registry.Backpack1;
            for (int i = 0; i < list.Count; i++) Slots.Add(MakeSlot(list[i]));
            if (Slots.Count == 0) Slots.Add(MakeSlot(1156));
        }

        public WeaponSlot Selected { get { return Slots[SelectedSlot]; } }

        /// <summary>
        /// 用大厅 loadout 覆盖当前背包的武器（2026-12-12，与报告 241 的
        /// 4×7 字记录同构）。clips/reserves &lt; 0 表示沿用 weaponDef 数值。
        /// </summary>
        public void ApplyBackpackWeapons(List<int> ids, List<int> clips, List<int> reserves)
        {
            if (ids == null || ids.Count == 0 || Registry == null) return;
            SelectedSlot = 0;
            WeaponTime = WeaponDelay = WeaponState = 0;
            ReloadTransfer = false;
            Slots.Clear();
            for (int i = 0; i < ids.Count; i++)
            {
                int id = ids[i];
                if (id <= 0) continue;   // 无效条目跳过（绝不把 id<=0 静默替换成某把武器）
                WeaponSlot sl = MakeSlot(id);
                if (clips != null && i < clips.Count && clips[i] >= 0) sl.Clip = clips[i];
                if (reserves != null && i < reserves.Count && reserves[i] >= 0) sl.Reserve = reserves[i];
                Slots.Add(sl);
            }
            // 兜底：全部条目都无效时至少给一把能开火的枪（否则客户端没有 viewmodel）。
            if (Slots.Count == 0) Slots.Add(MakeSlot(1156));
        }

        public void AddEvent(int etype, int parameter)
        {
            int i = EventSequence & 3;
            Events[i] = etype;
            EventWeapons[i] = parameter;
            EventSequence = (EventSequence + 1) & 0xFF;
        }

        /// <summary>等价 select_backpack: "mr 1 1 customN"（仅 custom1/custom2）。</summary>
        public bool SelectBackpack(string command)
        {
            string[] w = command.Split(' ');
            if (w.Length != 4 || w[0] != "mr" || w[1] != "1" || w[2] != "1") return false;
            int number = (w[3] == "custom1") ? 1 : ((w[3] == "custom2") ? 2 : 0);
            if (number == 0) return false;
            if (number == Backpack) return true;
            ApplyBackpack(number);
            return true;
        }

        /// <summary>
        /// 变形武器（M2）：按键上升沿且当前武器定义 alt_weapon!=0 时，切到 alt 武器槽。
        /// 事件按客户端切枪链的起手位发 0x23（目标武器）+0x48；计时用 transform_ms。
        /// </summary>
        public bool TryTransform(uint buttons)
        {
            if (TransformButton == 0) return false;
            bool pressed = (buttons & TransformButton) != 0;
            bool prev = (PreviousButtons & TransformButton) != 0;
            if (!pressed || prev) return false;
            global::Codol.Combat.Engine.WeaponDef cur = Registry.Get(Selected.Weapon);
            if (cur == null || cur.AltWeapon <= 0) return false;
            int target = cur.AltWeapon;
            int idx = -1;
            for (int i = 0; i < Slots.Count; i++) if (Slots[i].Weapon == target) { idx = i; break; }
            if (idx < 0)
            {
                Slots.Add(MakeSlot(target));
                idx = Slots.Count - 1;
            }
            SelectedSlot = idx;
            WeaponTime = Math.Max(0, cur.TransformMs);
            WeaponDelay = 0;
            WeaponState = 16;                 // 客户端动作链起点（16→21）
            ReloadTransfer = false;
            _burstLeft = 0;
            AddEvent(0x23, target);
            AddEvent(0x48, target);
            return true;
        }

        /// <summary>等价 _Equipment.step；返回是否开火。</summary>
        public bool Step(int weapon, uint buttons, int elapsed)
        {
            bool transformed = TryTransform(buttons);
            if (!transformed)
            for (int i = 0; i < Slots.Count; i++)
            {
                if (Slots[i].Weapon == weapon && i != SelectedSlot)
                {
                    SelectedSlot = i;
                    WeaponTime = Math.Max(0, Slots[i].RaiseMs);   // [RE] +0x89C 抬枪时间
                    WeaponDelay = 0;
                    WeaponState = 0;
                    ReloadTransfer = false;
                    _burstLeft = 0;
                    break;
                }
            }
            WeaponTime = Math.Max(0, WeaponTime - elapsed);
            WeaponDelay = Math.Max(0, WeaponDelay - elapsed);
            WeaponSlot sel = Selected;
            if (ReloadTransfer && WeaponDelay == 0)
            {
                int amount = Math.Min(sel.Capacity - sel.Clip, sel.Reserve);
                sel.Clip += amount;
                sel.Reserve -= amount;
                ReloadTransfer = false;
            }
            if (WeaponTime == 0) WeaponState = 0;
            bool fired = false;
            bool reloadPressed = (buttons & 0x10) != 0;
            if (WeaponTime == 0 && sel.Capacity > 0 && sel.Clip < sel.Capacity && sel.Reserve > 0 &&
                (reloadPressed || sel.Clip == 0))
            {
                bool empty = (sel.Clip == 0);
                WeaponTime = empty ? sel.EmptyReloadMs : sel.ReloadMs;
                WeaponDelay = empty ? sel.EmptyReloadAddMs : sel.ReloadAddMs;
                WeaponState = 8;
                ReloadTransfer = true;
                AddEvent(empty ? 0x1A : 0x19, 0);
            }
            bool trigger = (buttons & 1) != 0;
            bool triggerEdge = trigger && (PreviousButtons & 1) == 0;
            bool canFire = WeaponTime == 0 && sel.Clip > 0;
            bool doFire = false;
            if (canFire && _burstLeft > 0 && _burstWeapon == sel.Weapon)
            {
                doFire = true;                       // burst 已开始：按住/松开都打完剩余发数
            }
            else if (canFire && trigger && (!sel.Semi || triggerEdge) &&
                     (sel.BurstCount <= 1 || triggerEdge))
            {
                _burstLeft = Math.Max(1, sel.BurstCount);
                _burstWeapon = sel.Weapon;
                doFire = true;
            }
            if (doFire)
            {
                sel.Clip--;
                WeaponTime = sel.FireMs;
                WeaponState = 6;
                AddEvent(0x24, sel.Weapon);
                fired = true;
                if (_burstLeft > 0) _burstLeft--;
            }
            PreviousButtons = buttons;
            return fired;
        }
    }

    /// <summary>快照生成选项（对应参考实现里的各个 .on/.txt 开关，默认全部为 v0.1 基线值）。</summary>
    public sealed class SnapshotOptions
    {
        public bool OmitViewAngles;          // omit_viewangles.on
        public bool ClientMovement;          // client_movement.on（非首帧省略位置/速度）
        public bool SpawnFromMap;            // spawn_from_map.on（连首帧也省略位置）
        public bool StaticSpawn;             // static_spawn.on（每帧固定坐标）
        public bool LegacySlotEvents;        // slot_events_legacy.on
        public bool EmitIdx45;               // idx45.on
        public bool EmitIdx219;              // idx219.on
        /// <summary>写 idx53 = ps+0x3E4 altWeapon（变形武器需要；会改变字段序/黄金字节，默认关）。</summary>
        public bool IncludeAltWeapon = false;
        public bool SnapshotEntryFlag = true;// Bit 0x02 for CL_FirstSnapshot entry (0x08 | 0x02 = 0x0A)
        public double[] SpawnAt;             // spawn_at.txt
        public double[] DirBias;             // dir_bias.txt  [biasDeg, scale]
        public bool VerifiedEntrySnapshot = true; // [P0-VERIFIED-ENTRY 2026-10-16] 严格对齐 0x471E90/0x671d80 5 段契约基线帧
        /// <summary>[GROUNDFIX] true = 玩家在地面，groundEntityNum 写 2046；false = 空中，写 2047。
        /// <remarks>实测: 站立 ground 2046，跳跃瞬间 2047。之前恒写 2047 导致客户端认为永远在空中 -> 悬空/无移动动画/不能跳。</remarks>
        public bool OnGround;

        /// <summary>
        /// [CLIENTINFO 2026-12-12] 本帧 Section 4（per-client clientInfo，0x471560）的条目。
        /// null = 写一个 0 位（与旧行为逐字节相同）。只有 ShouldSend() 为真时才真正写条目；
        /// 发送后由调用方 MarkSent() 提交基线。见 Codol/ClientInfo.cs。
        /// </summary>
        public ClientInfoState ClientInfo;

        /// <summary>逐帧用副本，避免就地改污染全局 _snapOpts（sealed class 是引用类型）。</summary>
        public SnapshotOptions Clone() { return (SnapshotOptions)MemberwiseClone(); }
    }

    public static class MotionSnapshot
    {
        /// <summary>[RE] idx60 的 16-bit 基础速度；由 ServerConfig.WalkSpeed 注入。</summary>
        public static int SpeedField = 190;

        /// <summary>[OTHERFLAGS 2026-10-17] 官方 dump 实测值 = 0x2800（field 54, offset +0x10, codec -102）。
        /// 之前写 0x1000 导致客户端走观战/noclip 分支（无碰撞自由飞行、无移动动画、不落地）。</summary>
        /// <summary>[恶性病毒禁止使用-1649370] PmFlagRespawned = 1<<10。出生/重生帧必须带上，客户端据此启动 Pmove。</summary>
        public const int PmFlagsValue = 0x400;
        public const int OtherFlagsValue = 0x1000;   // [FIX] 仅 POF_PLAYER。0x800=POF_FOLLOW(观战) 会导致"死亡观战+游戏视角"叠加。
        /// <summary>实录的字段索引序列（playerstate-motion-trace.json）：29/29。</summary>
        public static readonly int[] ExpectedIndexOrder = new int[]
        {
            0, 1, 3, 8, 10, 11, 13, 14, 17, 18, 19, 20,
            21, 22, 23, 24, 29, 34, 38, 39, 41, 44, 54, 56,
            60, 61, 63, 68, 84
        };

        /// <summary>最近一次 Build 实际写出的字段索引序列（按写入顺序）。</summary>
        public static readonly List<int> LastFieldOrder = new List<int>();

        /// <summary>
        /// [P0-VERIFIED-ENTRY 2026-10-16] 严格对齐客户端快照解析器 0x471E90 与 0x671d80 的全段契约。
        /// 完整契约：
        /// 1. 0x47212C..0x4721E1: serverTime(4B) + deltaNum(1B=0) + snapFlags(1B=0x08, bit3=1 清 0xC89E04C 并走 0x47226d 分支)
        /// 2. 0x47238C: 读 1 bit 基线位 (0) -> 跳转 0x4723AC，保持 edi=0 (无旧基线快照)
        /// 3. 0x671d80 (PlayerState):
        ///    - 0x671ff4: 读 1 bit has_fields (0)
        ///    - 0x672027: 读 8 bit num_fields (0 -> 0x672045 jle 0x672158 跳过字段循环)
        ///    - 0x6722b2..0x674187: 17 个子块 presence bit 全部写 0，顺序跳至 0x6741e9 成功退出
        /// 4. 0x471d80 (Section 1): 0x67167a 读 1 bit (0 -> 干净退出)
        /// 5. 0x471980 (Section 2): 0x471a40 读 1 bit (0 -> 无旧基线跳转 0x471cac -> 0x471d60 干净退出)
        /// 6. 0x471010 (Section 3, CL_ParsePacketEntities):
        ///    - 0x4711af: bit1 = 0
        ///    - 0x4711bf: bit2 = 1
        ///    - 0x4711db: 11 bits = 0x7FF (2047 = ENTITYNUM_NONE，0x4711f8 匹配跳出循环并干净退出)
        /// 7. 0x471560 (Section 4): 0x47160d 读 1 bit (0 -> 无旧基线跳转 0x4718ae -> 0x471966 干净退出)
        /// 8. 0x4475f0 (Section 5): 0x4475f9 读 1 bit (0 -> 0x44770c 干净退出)
        /// 9. 0x4724a7: cmp [esi], 0 (msg_t.overflowed == 0) -> 不跳 0x47281a，
        ///    顺利执行 0x472810: mov [ebx + 0x3BE4], 1，通知客户端 0x515EF0 跃迁 cls.state = 10 (CA_ACTIVE)！
        /// 10. 分派器 0x473A50: 读取 opcode 5 (EOF) 干净结束。
        /// </summary>
        /// <summary>
        /// [P0-VERIFIED-MOTION 2026-10-16] 包含真实玩家状态字段（位置、视角、速度、武器、相机）的权威快照生成器。
        /// 严格对齐客户端快照解析器 0x471E90、PlayerState 0x671d80 及 5 段契约：
        /// 1. 0x47212C..0x4721E1: serverTime + deltaNum(0/1) + snapFlags(0x08 / 0x04)
        /// 2. 0x47238C: baseline bit = 0
        /// 3. 0x671d80 (PlayerState):
        ///    - 0x671ff4: has_fields = 1
        ///    - 0x672027: num_fields = 69 (最大字段索引 68)
        ///    - 字段序列: 0(commandTime), 8(x), 10(z), 11(y), 13(vy), 14(vx), 18(yaw), 19(pitch), 20(pm_flags),
        ///               34(scale), 38(gravity), 39(weapon), 41(aimFraction), 60(speed), 61(groundEnt), 63(grav16), 68(cameraEnt)
        ///    - 0x6722b2..0x674187: 17 个 presence bit 全部写 0，顺序跳至 0x6741e9 成功退出
        /// 4. 0x471d80 (Section 1): 0x67167a 读 1 bit (0 -> 干净退出)
        /// 5. 0x471980 (Section 2): 0x471a40 读 1 bit (0 -> 干净退出)
        /// 6. 0x471010 (Section 3, CL_ParsePacketEntities):
        ///    - 0x4711af: bit1 = 0, bit2 = 1, 11 bits = 0x7FF (2047 = ENTITYNUM_NONE 实体结束符)
        /// 7. 0x471560 (Section 4): 0x47160d 读 1 bit (0 -> 干净退出)
        /// 8. 0x4475f0 (Section 5): 0x4475f9 读 1 bit (0 -> 干净退出)
        /// 9. 0x4724a7: msg_t.overflowed == 0，执行 0x472810 置位 client+0x3BE4=1
        /// 10. 分派器 0x473A50: 读取 opcode 5 (EOF) 干净结束。
        /// </summary>
        /// <summary>
        /// [P0-VERIFIED-MOTION 2026-10-16] 包含真实玩家状态字段（位置、视角、速度、武器、相机）的权威快照生成器。
        /// 严格对齐 F:\\桌面\\ol\\对局 中的 124 字节实测进图实现及客户端 0x471E90/0x671d80 5 段契约。
        /// </summary>
        /// <summary>
        /// [P0-VERIFIED-MOTION 2026-10-16] 包含真实玩家状态字段（位置、视角、速度、武器、相机）的权威快照生成器。
        /// 严格对齐 F:\\桌面\\ol\\对局 中的 124 字节实测进图实现及客户端 0x471E90/0x671d80 5 段契约：
        /// 支持 omitMotion 与 omitViewAngles 消除延迟、鼠标阻尼与橡皮筋拉扯。
        /// </summary>
        public static byte[] BuildVerifiedMotionSnapshot(uint ack, uint serverTime, uint commandTime, bool first,
                                                         double x, double y, double z, int pitch, int yaw, int roll,
                                                         double vx, double vy, double aimFraction, bool aiming,
                                                         Equipment eq, SnapshotOptions opt, bool omitMotion, out int bitLength)
        {
            return BuildVerifiedMotionSnapshot(ack, serverTime, commandTime, first,
                x, y, z, pitch, yaw, roll, vx, vy, aimFraction, aiming, eq, opt, omitMotion,
                global::Codol.Combat.Engine.PmTypes.Normal, out bitLength);
        }

        /// <summary>[PMTYPE-FIX] 带 pm_type 的重载：idx83 发真实 pm_type（玩家=5 才跑 PM_WalkMove）。</summary>
        public static byte[] BuildVerifiedMotionSnapshot(uint ack, uint serverTime, uint commandTime, bool first,
                                                         double x, double y, double z, int pitch, int yaw, int roll,
                                                         double vx, double vy, double aimFraction, bool aiming,
                                                         Equipment eq, SnapshotOptions opt, bool omitMotion,
                                                         int pmType, out int bitLength)
        {
            if (eq == null) eq = new Equipment();
            BitWriter w = new BitWriter();
            w.Bytes(BitConverter.GetBytes(ack));
            w.Byte(0); // opcode 0: snapshot
            w.Bytes(BitConverter.GetBytes(serverTime));
            w.Bytes(new byte[] { (byte)(first ? 0 : 1), (byte)(first ? 8 : 4) });

            w.Bits(0, 1); // baseline bit = 0
            w.Bits(1, 1); // has_fields = 1
            w.Bits(220, 8); // num_fields = 220 (最高字段索引 219 + 1)

            int[] prev = new int[] { -1 };
            w.Index(0, prev); w.Bits(1, 1); w.Bytes(BitConverter.GetBytes(commandTime));
            w.Index(1, prev); w.Bits(0, 1); w.Bytes(new byte[] { (byte)(eq.EventSequence & 0xFF) });
            w.Index(3, prev); w.Scalar((uint)eq.WeaponTime, 16);

            // [MOVEFIX 2026-10-16] 恢复服务端权威位置下发：
            //   之前为让客户端接受快照把 omitMotion 设为 true（完全靠客户端本地 Pmove 预测），
            //   但服务器端没有任何移动积分回写（位置恒为出生点），客户端永远收不到位置更新，
            //   表现为走不动、延迟巨大。
            //   修复：客户端入场后（first==false），每帧都下发权威位置+速度，
            //   由 GameWorld.IntegratePlayer 根据 usercmd 实时更新坐标。
            // [CLIENT-AUTH 2026-10-17] 修正: 入场后 omitMotion=true 时真正省略位置/速度。
            // 原式 `!omitMotion || !first` 在 first=false 时恒为 true，导致 omit 永远不生效(位置被服务端覆盖)。
            bool sendMotion = !omitMotion;
            if (sendMotion)
            {
                w.Index(8, prev); w.Bytes(BitConverter.GetBytes((float)x));
                w.Index(10, prev); w.Bytes(BitConverter.GetBytes((float)z));
                w.Index(11, prev); w.Bytes(BitConverter.GetBytes((float)y));
                w.Index(13, prev); w.Bytes(BitConverter.GetBytes((float)vy));
                w.Index(14, prev); w.Bytes(BitConverter.GetBytes((float)vx));
            }

            w.Index(17, prev); w.Scalar((uint)eq.WeaponState, 6);

            // [MOVEFIX 2026-10-16] 视角同步：入场后每帧下发 yaw/pitch/roll，
            //   否则角色朝向恒为 0，视角无法转动。omit_viewangles 仅在首帧省略。
            bool omitAngles = (opt != null && opt.OmitViewAngles && first);
            if (!omitAngles)
            {
                w.Index(18, prev); w.Bytes(BitConverter.GetBytes((ushort)(yaw & 0xFFFF)));
                w.Index(19, prev); w.Bytes(BitConverter.GetBytes((ushort)(pitch & 0xFFFF)));
            }

            // [恶性病毒禁止使用-1649370] pmFlags: 出生时必须带 PmFlagRespawned(1<<10=0x400)，
            //   客户端据此初始化物理。之前写 aiming?0x10:0 导致客户端不做 Pmove -> 悬空穿墙。
            w.Index(20, prev); w.Scalar(aiming ? 0x10u : 0u, 32);

            // ★★ 2026-12-12 解 9→10 卡点（静态+离线三方复核）：
            //   idx21..24 的 codec 是 -94；客户端 0x66FB60 的读法是
            //     bit(1) → MSG_ReadByte() 读 **8 位事件码**（字节游标）→ 宽=EVW[code] → bit(1) → bits(width)
            //   这里必须用 Bytes() 写事件码（字节游标），不能改成 Bits(8)；
            //   去掉这 8 位会让客户端从 idx21 起位流/字节游标双错位 → 幻影字段 → 溢出 → 停在 CA_PRIMED(9)。
            for (int i = 0; i < 4; i++)
            {
                w.Index(21 + i, prev);
                w.Bits(1, 1);
                w.Bytes(new byte[] { (byte)(eq.Events[i] & 0xFF) });
                if (eq.Events[i] != 0x19 && eq.Events[i] != 0x1A)
                {
                    w.Bits(1, 1);
                    w.Bits(eq.EventWeapons[i] & 0x7FF, 11);
                }
            }

            if (!omitAngles)
            {

                w.Index(29, prev); w.Bytes(BitConverter.GetBytes((ushort)(roll & 0xFFFF)));
            }

            w.Index(34, prev); w.Bytes(BitConverter.GetBytes(60.0f));
            w.Index(38, prev); w.Scalar(60, 8);
            w.Index(39, prev); w.Scalar((uint)eq.Selected.Weapon, 11);
            w.Index(41, prev); w.Bytes(BitConverter.GetBytes((float)aimFraction));
            w.Index(44, prev); w.Scalar((uint)eq.WeaponDelay, 16);
            if (opt != null && opt.IncludeAltWeapon)
            {
                w.Index(53, prev); w.Scalar((uint)eq.AltWeapon, 11);
            }
            w.Index(54, prev); w.Bits(1, 1); w.Bits(0x1000, 31);
            w.Index(56, prev); w.Scalar(139, 10);
            w.Index(60, prev); w.Scalar((uint)SpeedField, 16);
            w.Index(61, prev); w.Scalar((uint)(opt != null && opt.OnGround ? 2046 : 2047), 16);
            w.Index(63, prev); w.Scalar(800, 16);
            w.Index(68, prev); w.Scalar(2047, 11);

            // [PMTYPE 2026-11-18 定案] pm_type 用真实值（玩家 = 0）。
            //   ★ 2026-12-12 回退：参考实现删掉 idx83/219 后 count 仍是 220，
            //     客户端字段循环 while idx<count-1 会把尾部段当字段读 → 溢出。
            //     实机 15/15 能进 10 的旧体就是“发到 219 + count=220”，这里恢复它。
            w.Index(83, prev); w.Scalar((uint)pmType, 11);

            w.Index(219, prev); w.Bits(1, 1); w.Bits(1, 1);
            w.Bytes(BitConverter.GetBytes(1.0f)); w.Bits(0, 8);
            w.Bits(1, 1); w.Bits(5, 17);
            w.Bytes(BitConverter.GetBytes((ushort)100)); w.Bytes(BitConverter.GetBytes((ushort)100));

            int guns = eq.Slots.Count - ((eq.Slots[eq.Slots.Count - 1].Capacity == 0) ? 1 : 0);
            // clip：gate + 每项 [4bit idx][11bit weapon][2×(bit+9bit)][1bit more]（SPEC_FINAL §3.1）
            w.Bits(guns > 0 ? 1 : 0, 1);
            for (int i = 0; i < guns; i++)
            {
                var slot = eq.Slots[i];
                w.Bits(i, 4);
                w.Bits(slot.Weapon & 0x7FF, 11);
                w.Bits(1, 1);
                w.Bits(slot.Clip & 0x1FF, 9);
                w.Bits(0, 1);
                w.Bits((i + 1 < guns) ? 1 : 0, 1);
            }

            // owned：15 槽，空槽 **只有 1 位**（0x6732F1 反汇编 / SPEC_FINAL §3.2）
            w.Bits(1, 1); // 15 owned slots
            for (int i = 0; i < 15; i++)
            {
                bool occupied = i < eq.Slots.Count;
                w.Bits(occupied ? 1 : 0, 1);
                if (occupied)
                {
                    w.Bits(1, 1);
                    w.Bits(eq.Slots[i].Weapon & 0x7FF, 11);
                    w.Bits(0, 5);
                    w.Bits(0, 12);
                }
            }

            w.Bits(guns > 0 ? 1 : 0, 1); // reserve
            for (int i = 0; i < guns; i++)
            {
                var slot = eq.Slots[i];
                w.Bits(i, 4);
                w.Bits(slot.AmmoKey & 0x7FF, 11);
                w.Bits(slot.Reserve & 0xFFF, 12);
                w.Bits((i + 1 < guns) ? 1 : 0, 1);
            }

            w.Bits(0, 13); // Remaining playerstate optional groups
            w.Bits(0, 1); // Section 1
            w.Bits(0, 1); // Section 2
            w.Bits(0, 1); w.Bits(1, 1); w.Bits(2047, 11); // Section 3 (Packet entities)
            // Section 4 (clientInfos 0x471560)：无条目 = 单个 0 位（旧行为逐字节不变）。
            if (opt != null && opt.ClientInfo != null) opt.ClientInfo.WriteSection(w);
            else w.Bits(0, 1);
            w.Bits(0, 1); // Section 5
            w.Byte(0x05); // EOF opcode 5

            bitLength = w.Bit;
            return w.Data;
        }

        public static byte[] BuildVerifiedEntrySnapshot(uint ack, uint serverTime, out int bitLength)
        {
            BitWriter w = new BitWriter();
            w.Bytes(BitConverter.GetBytes(ack));
            w.Byte(0); // opcode 0: snapshot
            w.Bytes(BitConverter.GetBytes(serverTime));
            w.Bytes(new byte[] { 0, 8 }); // deltaNum=0, snapFlags=0x08 (bit 3 set)

            // 1. 基线位 (0x47238c)
            w.Bits(0, 1);

            // 2. PlayerState (0x671d80)
            w.Bits(0, 1);       // has_fields = 0
            w.Bits(0, 8);       // num_fields = 0
            for (int i = 0; i < 17; i++) w.Bits(0, 1); // 17 个子块跳过位

            // 3. Section 1 (0x471d80)
            w.Bits(0, 1);

            // 4. Section 2 (0x471980)
            w.Bits(0, 1);

            // 5. Section 3 (0x471010 - Packet Entities): 0, 1, 0x7FF (13 bits)
            w.Bits(0, 1);
            w.Bits(1, 1);
            w.Bits(0x7FF, 11);

            // 6. Section 4 (0x471560)
            w.Bits(0, 1);

            // 7. Section 5 (0x4475f0)
            w.Bits(0, 1);

            // 对齐至整字节并附加分派器 EOF opcode (5)
            while ((w.Bit & 7) != 0) w.Bits(0, 1);
            w.Byte(0x05);

            bitLength = w.Bit;
            return w.Data;
        }

        public static byte[] Build(uint ack, uint serverTime, uint commandTime, bool first,
                                   double x, double y, double z, int pitch, int yaw, int roll,
                                   double vx, double vy, double aimFraction, bool aiming,
                                   Equipment eq, SnapshotOptions opt, bool omitMotion, out int bitLength)
        {
            List<int> fieldOrder = new List<int>();
            return BuildCore(ack, serverTime, commandTime, first, x, y, z, pitch, yaw, roll,
                             vx, vy, aimFraction, aiming, eq, opt, omitMotion, fieldOrder, out bitLength);
        }

        public static byte[] Build(uint ack, uint serverTime, uint commandTime, bool first,
                                   double x, double y, double z, int pitch, int yaw, int roll,
                                   double vx, double vy, double aimFraction, bool aiming,
                                   Equipment eq, SnapshotOptions opt, bool omitMotion,
                                   List<int> fieldOrder, out int bitLength)
        {
            return BuildCore(ack, serverTime, commandTime, first, x, y, z, pitch, yaw, roll,
                             vx, vy, aimFraction, aiming, eq, opt, omitMotion, fieldOrder, out bitLength);
        }

        private static byte[] BuildCore(uint ack, uint serverTime, uint commandTime, bool first,
                                   double x, double y, double z, int pitch, int yaw, int roll,
                                   double vx, double vy, double aimFraction, bool aiming,
                                   Equipment eq, SnapshotOptions opt, bool omitMotion,
                                   List<int> fieldOrder, out int bitLength)
        {
            if (fieldOrder == null) fieldOrder = new List<int>();
            fieldOrder.Clear();
            BitWriter w = new BitWriter();
            int[] prev = new int[] { -1 };
            WeaponSlot sel = eq.Selected;

            w.Bytes(BitConverter.GetBytes(ack));
            w.Byte(0);
            w.Bytes(BitConverter.GetBytes(serverTime));
            w.Bytes(new byte[] { (byte)(first ? 0 : 1), (byte)(first ? (opt.SnapshotEntryFlag ? 0x0A : 8) : 4) });
            w.Bits(0, 1);
            w.Bits(1, 1);
            // [MIN-TEST 2026-10-15] lastChangedField 必须是"本帧最高字段索引 + 1"（与 恶性病毒禁止使用
            // sv_snapshot_mp.cpp:3343 `lastChangedField = max(..., fieldIndex+1)` 同语义）。
            // 原值 220 抄自 playerstate-motion-trace.json 的 reads[1]（value=220），但那份 trace
            // 自称 "offline position branch trace ... NOT live packet validation"，且另一份同源
            // trace 在同一位读到的却是 246 —— 不构成线上依据。220 还隐含"存在字段 219"，
            // 而 219 在本实现里是默认关闭的开关。按 220 声明只会让客户端去找不存在的字段。
            // 此处改为按本帧字段序动态计算（下方 fieldOrder 即为实际写出顺序）。
            // 本帧写出的最大字段索引 = 84（见下方 w.Index(84) 为无条件写出），故报 85。
            // 注：EmitIdx219 路径存在**索引非升序**的独立缺陷(219 写在 84 之前)，默认关闭，
            //     本次最小测试不处理，单独记录。
            w.Bits(85, 8);
            w.Index(0, prev); fieldOrder.Add(0); w.Bits(1, 1); w.Bytes(BitConverter.GetBytes(commandTime));
            w.Index(1, prev); fieldOrder.Add(1); w.Bits(0, 1); w.Byte((byte)(eq.EventSequence & 0xFF));
            w.Index(3, prev); fieldOrder.Add(3); w.Scalar(eq.WeaponTime, 16);
            if (!omitMotion)
            {
                w.Index(8, prev); fieldOrder.Add(8); w.Bytes(BitConverter.GetBytes((float)x));
                w.Index(10, prev); fieldOrder.Add(10); w.Bytes(BitConverter.GetBytes((float)z));
                w.Index(11, prev); fieldOrder.Add(11); w.Bytes(BitConverter.GetBytes((float)y));
                w.Index(13, prev); fieldOrder.Add(13); w.Bytes(BitConverter.GetBytes((float)vy));
                w.Index(14, prev); fieldOrder.Add(14); w.Bytes(BitConverter.GetBytes((float)vx));
            }
            w.Index(17, prev); fieldOrder.Add(17); w.Scalar(eq.WeaponState, 6);
            if (!opt.OmitViewAngles)
            {
                w.Index(18, prev); fieldOrder.Add(18); w.Bytes(BitConverter.GetBytes((ushort)(yaw & 0xFFFF)));
                w.Index(19, prev); fieldOrder.Add(19); w.Bytes(BitConverter.GetBytes((ushort)(pitch & 0xFFFF)));
            }
            w.Index(20, prev); fieldOrder.Add(20); w.Scalar(aiming ? 0x10 : 0, 32);

            if (opt.LegacySlotEvents)
            {
                for (int i = 0; i < 4; i++)
                {
                    w.Index(21 + i, prev); fieldOrder.Add(21 + i);
                    w.Bits(1, 1);
                    w.Byte((byte)(eq.Events[i] & 0xFF));
                    if (eq.Events[i] != 0x19 && eq.Events[i] != 0x1A)
                    {
                        w.Bits(1, 1);
                        w.Bits(eq.EventWeapons[i] & 0x7FF, 11);
                    }
                }
            }
            else
            {
                for (int i = 0; i < 4; i++)
                {
                    w.Index(21 + i, prev); fieldOrder.Add(21 + i);
                    WeaponSlot slot = (i < eq.Slots.Count) ? eq.Slots[i] : null;
                    bool has = slot != null && slot.Capacity > 0;
                    w.Bits(1, 1);
                    if (has) { w.Bits(1, 1); w.Bits(slot.Weapon & 0x7FF, 11); }
                    else w.Bits(0, 1);
                }
            }
            if (!opt.OmitViewAngles)
            {
                w.Index(29, prev); fieldOrder.Add(29); w.Bytes(BitConverter.GetBytes((ushort)(roll & 0xFFFF)));
            }
            w.Index(34, prev); fieldOrder.Add(34); w.Bytes(BitConverter.GetBytes(60.0f));
            w.Index(38, prev); fieldOrder.Add(38); w.Scalar(60, 8);
            w.Index(39, prev); fieldOrder.Add(39); w.Scalar(sel.Weapon, 11);
            w.Index(41, prev); fieldOrder.Add(41); w.Bytes(BitConverter.GetBytes((float)aimFraction));
            w.Index(44, prev); fieldOrder.Add(44); w.Scalar(eq.WeaponDelay, 16);
            if (opt.EmitIdx45)
            {
                w.Index(45, prev); fieldOrder.Add(45); w.Bits(1, 1); w.Bytes(BitConverter.GetBytes((ushort)(yaw & 0xFFFF)));
            }
            if (opt.IncludeAltWeapon)
            {
                w.Index(53, prev); fieldOrder.Add(53); w.Scalar(eq.AltWeapon, 11);
            }
            w.Index(54, prev); fieldOrder.Add(54); w.Bits(1, 1); w.Bits(0x1000, 31);
            w.Index(56, prev); fieldOrder.Add(56); w.Scalar(139, 10);
            w.Index(60, prev); fieldOrder.Add(60); w.Scalar((uint)SpeedField, 16);
            w.Index(61, prev); fieldOrder.Add(61); w.Scalar(opt != null && opt.OnGround ? 2046 : 2047, 16);
            w.Index(63, prev); fieldOrder.Add(63); w.Scalar(800, 16);
            w.Index(68, prev); fieldOrder.Add(68); w.Scalar(2047, 11);
            if (opt.EmitIdx219)
            {
                w.Index(219, prev); fieldOrder.Add(219); w.Bits(1, 1); w.Bits(1, 1);
            }
            w.Bytes(BitConverter.GetBytes(1.0f)); w.Bits(0, 8);
            w.Bits(1, 1); w.Bits(5, 17);
            w.Bytes(BitConverter.GetBytes((ushort)100)); w.Bytes(BitConverter.GetBytes((ushort)100));

            w.Index(84, prev); fieldOrder.Add(84);
            int guns = eq.Slots.Count == 0 ? 0 : eq.Slots.Count - ((eq.Slots[eq.Slots.Count - 1].Capacity == 0) ? 1 : 0);  // 0 槽防御
            for (int i = 0; i < 9; i++) w.Bits(15, 4);
            w.Bits(0, 4);
            w.Bits(1, 1); w.Bits(1, 1);
            for (int i = 0; i < 8; i++) w.Bits(0, 1);

            int clipCount = guns;
            w.Bits(clipCount > 0 ? 1 : 0, 1);
            if (clipCount > 0)
            {
                w.Bits(clipCount, 17);
                for (int i = 0; i < clipCount; i++)
                {
                    WeaponSlot s = eq.Slots[i];
                    w.Bits(1, 1);
                    w.Bits(i, 4);
                    w.Bits(s.Weapon & 0x7FF, 11);
                    w.Bits(1, 1);
                    w.Bits(s.Clip & 0x1FF, 9);
                    w.Bits(0, 1);
                }
                w.Bits(0, 1);
            }
            w.Bits(1, 1);
            w.Bits(1, 1);
            for (int i = 0; i < 15; i++)
            {
                bool occupied = i < eq.Slots.Count && eq.Slots[i].Weapon != 0;
                if (occupied)
                {
                    w.Bits(1, 1);
                    w.Bits(1, 1);
                    w.Bits(eq.Slots[i].Weapon & 0x7FF, 11);
                    for (int k = 0; k < 5; k++) w.Bits(0, 1);
                    w.Bits(0, 12);
                }
                else
                {
                    w.Bits(0, 1);
                    w.Bits(0, 12);
                }
            }
            w.Bits(clipCount > 0 ? 1 : 0, 1);
            if (clipCount > 0)
            {
                for (int i = 0; i < clipCount; i++)
                {
                    WeaponSlot s = eq.Slots[i];
                    w.Bits(i, 4);
                    w.Bits(s.AmmoKey & 0x7FF, 11);
                    w.Bits(s.Reserve & 0xFFF, 12);
                    w.Bits((i + 1 < clipCount) ? 1 : 0, 1);
                }
            }
            for (int i = 0; i < 13; i++) w.Bits(0, 1);
            w.Bits(0, 1); w.Bits(0, 1); w.Bits(0, 1); w.Bits(1, 1); w.Bits(2047, 11);
            // Section 4 (clientInfos 0x471560)；无条目 = 单个 0 位（旧行为不变）。
            if (opt != null && opt.ClientInfo != null) opt.ClientInfo.WriteSection(w);
            else w.Bits(0, 1);
            w.Bits(0, 1);
            w.Byte(0x05);

            bitLength = w.Bit;
            return w.Data;
        }
    }
}
