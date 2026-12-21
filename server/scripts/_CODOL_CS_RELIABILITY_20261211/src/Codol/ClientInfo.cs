// CODOL Combat Server v0.1 -- 快照 Section 4：per-client clientInfo（角色外观）
//
// 线格式来源 = **本 build 客户端自己的解析器**（不是猜测、不是别的 build）：
//   CL_ParseClientInfos 0x471560
//     外层：bit(1=还有条目,0=段结束) | bit(1=连续号/0=绝对)+[5bit] |
//           bit(1=跳过本条,0=字段块跟随)
//     字段块：MSG_ReadDeltaFields 0x670FF0
//           bit(1=delta 路径,0=全量从基线拷贝) | 7bit 变更字段数 |
//           每个变更字段：一元跳号（(idx-last-1) 个 0 + 1） + 值编码
//     值编码 0x6701D0 默认分支（codec>0）：
//           value==0 -> 1 个 0 位；否则 1 个 1 位 + bits 位 (value ^ (baseline & mask))
//   字段表 entityState_c @ 0xDA8078，87 项，结构 stride 0x160（=352B）。
//
// 本文件只实现"角色外观"需要的字段（全部为 codec>0 的默认编码）：
//   17 modelIndex        4b  clientState +0x150   （1..0xF；0 = 不写模型名 -> 玩家不可见）
//   18 faction           1b  +0x154
//   19 female            1b  +0x158
//   20 characterItemId  16b  +0x7C               （角色 item id，如 545=cha_infbasea）
//   21..32 optionMask   12×32b = 384b  +0x4C..  （装备件在角色 optionList 里的下标位图）
//   36 team             11b  clientState +0x04   （必须 1/2，否则 sub_53F5F0 返回 0）
//   40 bodyModel        10b  +0x14               （模型 configstring 带基址 2568 的索引）
//   56 color             5b  +0x15C               （有效 0..3）
//
// 纪律（报告 341/348）：
//   · 未变化的条目**完全不提**（不能发"提到但没字段"形式；零售 0 次）；
//   · 变化时按整条记录与上一帧基线比较，只列变化的字段，值用 XOR 基线编码；
//   · 字段索引必须严格递增（乱序会把同一消息里之后的每个条目一起失步）。
using System;
using System.Collections.Generic;

namespace Codol.Combat.Codol
{
    /// <summary>
    /// 一条 clientInfo 的期望值 + 上一帧已发送基线（= 客户端当前状态）。
    /// 由主循环每帧刷新期望值；只有 <see cref="ShouldSend"/> 为真时才写进快照。
    /// </summary>
    public sealed class ClientInfoState
    {
        /// <summary>客户端号（槽位）。外层编号编码：连续 = last+1；否则 5 位绝对。</summary>
        public int ClientNum;

        // ---- 期望值（按字段表索引）----
        public int ModelIndex;        // 17
        public int Faction;           // 18
        public int Female;            // 19
        public int CharacterItemId;   // 20
        public int[] OptionMask = new int[12]; // 21..32
        public int Team = 1;          // 36
        public int BodyModel;         // 40
        public int Color;             // 56

        // ---- 上一帧已写出的值（= 客户端基线）----
        private bool _sent;
        private int _sentNum;
        private int _sentModel, _sentFaction, _sentFemale, _sentItem, _sentTeam, _sentBody, _sentColor;
        private readonly int[] _sentMask = new int[12];

        /// <summary>最近一次 <see cref="WriteSection"/> 是否真的写出了条目（供发送后提交基线）。</summary>
        public bool LastWriteHadEntry { get; private set; }

        /// <summary>是否已经至少成功提交过一次基线（仅观测用）。</summary>
        public bool HasSent { get { return _sent; } }

        /// <summary>
        /// 客户端 validCharacterCustomization 门槛（报告 315）：任一项失败时服务端必须丢弃外观，
        /// 否则客户端会把它当无效 customization（玩家整局不可见），而不是报错。
        /// </summary>
        public bool IsValid()
        {
            if (ModelIndex <= 0 || ModelIndex > 0xF) return false;
            if (Faction < 0 || Faction > 1) return false;
            if (Female < 0 || Female > 1) return false;
            if (Color < 0 || Color > 3) return false;
            if (Team != 1 && Team != 2) return false;
            if (CharacterItemId < 0 || CharacterItemId > 0xFFFF) return false;
            if (BodyModel < 0 || BodyModel > 0x3FF) return false;
            // characterItemId 或任一 selectionId 非零（characterItemId 刻意不单独阻断 spawn，
            // 但整条外观至少得有一个非零选择，否则没有任何可解析的角色）。
            bool any = CharacterItemId != 0;
            for (int i = 0; i < 12 && !any; i++) if (OptionMask[i] != 0) any = true;
            return any;
        }

        /// <summary>与已发送基线相比是否有变化（未发过 = 有）。</summary>
        public bool HasChanges()
        {
            if (!_sent) return true;
            if (ClientNum != _sentNum) return true;
            if (ModelIndex != _sentModel || Faction != _sentFaction || Female != _sentFemale) return true;
            if (CharacterItemId != _sentItem || Team != _sentTeam) return true;
            if (BodyModel != _sentBody || Color != _sentColor) return true;
            for (int i = 0; i < 12; i++) if (OptionMask[i] != _sentMask[i]) return true;
            return false;
        }

        public bool ShouldSend() { return IsValid() && ClientNum >= 0 && ClientNum <= 31 && HasChanges(); }

        /// <summary>客户端重载地图/新一局时 clientState 被清零 -> 服务端基线也必须回到"从未发送"。</summary>
        public void ResetBaseline()
        {
            _sent = false;
            _sentNum = 0;
            _sentModel = _sentFaction = _sentFemale = _sentItem = _sentTeam = _sentBody = _sentColor = 0;
            for (int i = 0; i < 12; i++) _sentMask[i] = 0;
            LastWriteHadEntry = false;
        }

        /// <summary>写 Section 4（单条目；无变化/无效时只写段终止位 0）。</summary>
        public void WriteSection(BitWriter w)
        {
            LastWriteHadEntry = false;
            if (w == null) return;
            if (!ShouldSend()) { w.Bits(0, 1); return; }

            // 外层：还有条目(1) + 编号。
            w.Bits(1, 1);
            if (ClientNum == 0)   // 段首 lastClientNum = -1 => 0 == last+1
            {
                w.Bits(1, 1);
            }
            else
            {
                w.Bits(0, 1);
                w.Bits(ClientNum & 0x1F, 5);
            }
            w.Bits(0, 1);   // 0 = 字段块跟随（1 = 提到但跳过；零售从不发）

            // 变更字段列表（必须严格递增）。
            List<int> idx = new List<int>(20);
            if (ModelIndex != SentOf(17)) idx.Add(17);
            if (Faction != SentOf(18)) idx.Add(18);
            if (Female != SentOf(19)) idx.Add(19);
            if (CharacterItemId != SentOf(20)) idx.Add(20);
            for (int i = 0; i < 12; i++) if (OptionMask[i] != _sentMask[i]) idx.Add(21 + i);
            if (Team != SentOf(36)) idx.Add(36);
            if (BodyModel != SentOf(40)) idx.Add(40);
            if (Color != SentOf(56)) idx.Add(56);

            // 字段块：delta 路径 + 7 位变更数。
            w.Bits(1, 1);
            w.Bits(idx.Count & 0x7F, 7);

            int last = -1;
            for (int k = 0; k < idx.Count; k++)
            {
                int f = idx[k];
                int gap = f - last - 1;             // 一元跳号：(gap) 个 0 + 1
                for (int i = 0; i < gap; i++) w.Bits(0, 1);
                w.Bits(1, 1);
                WriteDelta(w, ValueOf(f), SentOf(f), FieldBits(f));
                last = f;
            }

            // 段终止（下一个"还有条目"位为 0）。
            w.Bits(0, 1);
            LastWriteHadEntry = true;
        }

        /// <summary>发送成功后提交基线（必须在**本帧确实带上了该条目**之后调用）。</summary>
        public void MarkSent()
        {
            _sent = true;
            _sentNum = ClientNum;
            _sentModel = ModelIndex; _sentFaction = Faction; _sentFemale = Female;
            _sentItem = CharacterItemId; _sentTeam = Team; _sentBody = BodyModel; _sentColor = Color;
            for (int i = 0; i < 12; i++) _sentMask[i] = OptionMask[i];
        }

        private int ValueOf(int f)
        {
            switch (f)
            {
                case 17: return ModelIndex;
                case 18: return Faction;
                case 19: return Female;
                case 20: return CharacterItemId;
                case 36: return Team;
                case 40: return BodyModel;
                case 56: return Color;
                default: return (f >= 21 && f <= 32) ? OptionMask[f - 21] : 0;
            }
        }

        private int SentOf(int f)
        {
            if (!_sent) return 0;
            switch (f)
            {
                case 17: return _sentModel;
                case 18: return _sentFaction;
                case 19: return _sentFemale;
                case 20: return _sentItem;
                case 36: return _sentTeam;
                case 40: return _sentBody;
                case 56: return _sentColor;
                default: return (f >= 21 && f <= 32) ? _sentMask[f - 21] : 0;
            }
        }

        /// <summary>entityState_c (0xDA8078) 中本实现用到的字段位宽；未用字段返回 0。</summary>
        public static int FieldBits(int idx)
        {
            if (idx == 17) return 4;
            if (idx == 18) return 1;
            if (idx == 19) return 1;
            if (idx == 20) return 16;
            if (idx >= 21 && idx <= 32) return 32;
            if (idx == 36) return 11;
            if (idx == 40) return 10;
            if (idx == 56) return 5;
            return 0;
        }

        /// <summary>
        /// writeUnsignedDelta（报告 323 §6）：value==0 -> 1 个 0 位；否则 1 个 1 位 +
        /// bits 位 (value ^ (baseline &amp; mask))，LSB-first（= writePackedBits）。
        /// </summary>
        public static void WriteDelta(BitWriter w, int value, int baseline, int bits)
        {
            if (bits <= 0 || bits > 32) throw new ArgumentOutOfRangeException("bits");
            if (value == 0) { w.Bits(0, 1); return; }
            w.Bits(1, 1);
            int mask = (bits == 32) ? -1 : ((1 << bits) - 1);
            w.Bits((value ^ (baseline & mask)) & mask, bits);
        }
    }

    /// <summary>镜像解码结果（仅用于离线自测：证明编码器与客户端解析器同一套文法）。</summary>
    public sealed class ClientInfoDecoded
    {
        public int ClientNum;
        public int ModelIndex, Faction, Female, CharacterItemId;
        public int[] OptionMask = new int[12];
        public int Team, BodyModel, Color;
        public bool Skipped;

        public ClientInfoDecoded Clone()
        {
            ClientInfoDecoded c = (ClientInfoDecoded)MemberwiseClone();
            c.OptionMask = (int[])OptionMask.Clone();
            return c;
        }
    }

    /// <summary>
    /// CL_ParseClientInfos（0x471560）+ MSG_ReadDeltaFields（0x670FF0）+
    /// index-skip（0x670CB0/mode=1）+ 值读取（0x6701D0 默认分支 + 0x66FE30）的独立镜像。
    /// 它与编码器由同一份反汇编推导，但**代码路径独立**，用于往返自测。
    /// </summary>
    public static class ClientInfoCodec
    {
        public static List<ClientInfoDecoded> Decode(byte[] data, int startBit, out int endBit)
        {
            return Decode(data, startBit, null, out endBit);
        }

        /// <summary>
        /// <paramref name="baseline"/> = 客户端已有的条目（= 服务端上一帧写出的值）。
        /// 返回本段解析后各条目的值；未提到的条目**保持不动**（与客户端一致）。
        /// </summary>
        public static List<ClientInfoDecoded> Decode(byte[] data, int startBit,
                                                     IEnumerable<ClientInfoDecoded> baseline, out int endBit)
        {
            if (data == null) throw new ArgumentNullException("data");
            BitReader r = new BitReader(data, startBit);
            Dictionary<int, ClientInfoDecoded> live = new Dictionary<int, ClientInfoDecoded>();
            if (baseline != null)
                foreach (ClientInfoDecoded b in baseline) live[b.ClientNum] = b.Clone();
            List<ClientInfoDecoded> outList = new List<ClientInfoDecoded>();
            int lastNum = -1;
            while (r.ReadBit() != 0)
            {
                int num;
                if (r.ReadBit() != 0) num = lastNum + 1;
                else num = (int)r.ReadBits(5);
                lastNum = num;

                ClientInfoDecoded e;
                if (!live.TryGetValue(num, out e))
                {
                    e = new ClientInfoDecoded();
                    e.ClientNum = num;
                    live[num] = e;
                }

                if (r.ReadBit() != 0)   // 提到但跳过：保持基线
                {
                    e.Skipped = true;
                    outList.Add(e.Clone());
                    continue;
                }

                if (r.ReadBit() != 0)   // delta 路径
                {
                    int n = (int)r.ReadBits(7);
                    int idx = -1;
                    for (int k = 0; k < n; k++)
                    {
                        int zeros = 0;
                        while (r.ReadBit() == 0) zeros++;
                        int d = zeros + 1;      // 0x670CB0 mode=1 返回值
                        idx += d;
                        int bits = ClientInfoState.FieldBits(idx);
                        if (bits <= 0) throw new FormatException("clientInfo 字段索引不在表内: " + idx);
                        int baseVal = GetField(e, idx);
                        int value;
                        if (r.ReadBit() == 0) value = 0;
                        else
                        {
                            int mask = (bits == 32) ? -1 : ((1 << bits) - 1);
                            value = (int)(r.ReadBits(bits) ^ (uint)(baseVal & mask));
                        }
                        SetField(e, idx, value);
                    }
                }
                // bit==0：全量路径 = 从基线整体拷贝。镜像里基线就是 e 自身，无需动作。
                outList.Add(e.Clone());
            }
            endBit = r.Bit;
            return outList;
        }

        private static int GetField(ClientInfoDecoded e, int idx)
        {
            switch (idx)
            {
                case 17: return e.ModelIndex;
                case 18: return e.Faction;
                case 19: return e.Female;
                case 20: return e.CharacterItemId;
                case 36: return e.Team;
                case 40: return e.BodyModel;
                case 56: return e.Color;
                default: return (idx >= 21 && idx <= 32) ? e.OptionMask[idx - 21] : 0;
            }
        }

        private static void SetField(ClientInfoDecoded e, int idx, int v)
        {
            switch (idx)
            {
                case 17: e.ModelIndex = v; break;
                case 18: e.Faction = v; break;
                case 19: e.Female = v; break;
                case 20: e.CharacterItemId = v; break;
                case 36: e.Team = v; break;
                case 40: e.BodyModel = v; break;
                case 56: e.Color = v; break;
                default: if (idx >= 21 && idx <= 32) e.OptionMask[idx - 21] = v; break;
            }
        }

        private sealed class BitReader
        {
            private readonly byte[] _d;
            public int Bit;
            public BitReader(byte[] d, int startBit) { _d = d; Bit = startBit; }

            public int ReadBit()
            {
                int b = (_d[Bit >> 3] >> (Bit & 7)) & 1;
                Bit++;
                return b;
            }

            public uint ReadBits(int n)
            {
                uint v = 0;
                for (int i = 0; i < n; i++) v |= (uint)ReadBit() << i;
                return v;
            }
        }
    }
}
