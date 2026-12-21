// CODOL Combat Server v0.1 -- 客户端 usercmd / 可靠命令位级解析器
//
// 逐行移植自 REF_LOBBY_KIT/battle_server.py::_MixedReader / read_reliable / read_input
// （其本身又移植自第三方 CodolClientCommandReader）。
//
// ⚠️ 该编码有两套**交错**的游标：字节游标 cursor 与位游标 bit。
//    - Bits(n) 只在**字节对齐**时才把 bit 重置为 cursor*8 并推进 cursor；
//    - Bytes(n) 从 cursor 取、推进 cursor，**不动 bit**。
//    这套怪癖必须逐位复刻，不能"整理"成常规位流。
using System;
using System.Collections.Generic;

namespace Codol.Combat.Codol
{
    public sealed class TruncatedException : Exception
    {
        public TruncatedException(string msg) : base(msg) { }
    }

    /// <summary>等价 battle_server._UserCommand。</summary>
    public sealed class UserCommand
    {
        public uint Time;
        public uint Buttons;
        public int Pitch;
        public int Yaw;
        public int Roll;
        public int Weapon;
        public int Word22;
        public int Word24;
        public int Word34;
        public int PackedAngle;
        public int Move;
        public int Byte32;
        public int[] Extra = new int[5];

        public UserCommand Clone()
        {
            UserCommand c = new UserCommand();
            c.Time = Time; c.Buttons = Buttons; c.Pitch = Pitch; c.Yaw = Yaw; c.Roll = Roll;
            c.Weapon = Weapon; c.Word22 = Word22; c.Word24 = Word24; c.Word34 = Word34;
            c.PackedAngle = PackedAngle; c.Move = Move; c.Byte32 = Byte32;
            c.Extra = (int[])Extra.Clone();
            return c;
        }
    }

    public sealed class MixedReader
    {
        private readonly byte[] _d;
        public int Cursor;
        public int Bit;

        public MixedReader(byte[] data) { _d = data; Cursor = 0; Bit = 0; }

        public int Bits(int n)
        {
            int v = 0;
            for (int i = 0; i < n; i++)
            {
                if ((Bit & 7) == 0)
                {
                    if (Cursor >= _d.Length) throw new TruncatedException("Truncated bits");
                    Bit = Cursor * 8;
                    Cursor++;
                }
                v |= ((_d[Bit >> 3] >> (Bit & 7)) & 1) << i;
                Bit++;
            }
            return v;
        }

        public int Bytes(int n)
        {
            if (Cursor + n > _d.Length) throw new TruncatedException("Truncated bytes");
            int v = 0;
            for (int i = 0; i < n; i++)
            {
                v |= _d[Cursor] << (8 * i);
                Cursor++;
            }
            return v;
        }

        public uint BytesU(int n) { return unchecked((uint)Bytes(n)); }

        public string Text()
        {
            System.Text.StringBuilder sb = new System.Text.StringBuilder();
            for (int i = 0; i < 1024; i++)
            {
                int b = Bytes(1);
                if (b == 0) return sb.ToString();
                if (b < 32 || b > 126) throw new TruncatedException("Invalid command");
                sb.Append((char)b);
            }
            throw new TruncatedException("Command too long");
        }

        /// <summary>delta 读取: presence 位 → 有值则读 width 位/字节并 XOR key。</summary>
        public int Delta(int old, uint key, int width, bool aligned)
        {
            if (Bits(1) == 0) return old;
            int v = aligned ? Bytes(width / 8) : Bits(width);
            long mask = (width == 32) ? 0xFFFFFFFFL : ((1L << width) - 1L);
            return (int)(((long)v ^ (long)key) & mask);
        }
    }

    public static class ClientCommandReader
    {
        /// <summary>
        /// 等价 read_reliable: 只解可靠命令 (seq, text)，失败即停。
        /// 返回已解析的 (seq, text) 列表。
        /// </summary>
        public static System.Collections.Generic.List<KeyValuePair<uint, string>> ReadReliable(byte[] data)
        {
            var result = new System.Collections.Generic.List<KeyValuePair<uint, string>>();
            int bit = 0, cursor = 0;

            Func<int, int> bits = delegate(int width)
            {
                int value = 0;
                for (int i = 0; i < width; i++)
                {
                    if ((bit & 7) == 0)
                    {
                        if (cursor >= data.Length) throw new TruncatedException("bits");
                        bit = cursor * 8;
                        cursor++;
                    }
                    value |= ((data[bit >> 3] >> (bit & 7)) & 1) << i;
                    bit++;
                }
                return value;
            };

            try
            {
                for (int loop = 0; loop < 512; loop++)
                {
                    if (bits(3) != 2) break;
                    int c = cursor;
                    if (c + 4 > data.Length) break;
                    uint seq = BitConverter.ToUInt32(data, c);
                    c += 4;
                    int start = c;
                    while (c < data.Length && data[c] != 0 && c - start < 1024)
                    {
                        if (data[c] < 32 || data[c] > 126) throw new TruncatedException("Invalid command");
                        c++;
                    }
                    if (c >= data.Length || data[c] != 0 || seq == 0 || seq > 1000000) break;
                    if (result.Count > 0 && seq != (result[result.Count - 1].Key + 1)) break;
                    result.Add(new KeyValuePair<uint, string>(seq, System.Text.Encoding.ASCII.GetString(data, start, c - start)));
                    c++;
                    cursor = c;
                }
            }
            catch (TruncatedException)
            {
            }
            return result;
        }

        public sealed class ReadInputResult
        {
            public System.Collections.Generic.List<UserCommand> Inputs = new System.Collections.Generic.List<UserCommand>();
            public System.Collections.Generic.List<KeyValuePair<uint, string>> Reliable = new System.Collections.Generic.List<KeyValuePair<uint, string>>();
        }

        /// <summary>等价 read_input。</summary>
        public static ReadInputResult ReadInput(byte[] data, uint key, UserCommand baseline)
        {
            MixedReader r = new MixedReader(data);
            ReadInputResult res = new ReadInputResult();
            int opcode = r.Bits(3);
            while (opcode == 2 && res.Reliable.Count < 512)
            {
                uint seq = r.BytesU(4);
                string text = r.Text();
                if (seq == 0 || seq > 1000000 ||
                    (res.Reliable.Count > 0 && seq != res.Reliable[res.Reliable.Count - 1].Key + 1))
                    throw new TruncatedException("Reliable sequence");
                res.Reliable.Add(new KeyValuePair<uint, string>(seq, text));
                opcode = r.Bits(3);
            }
            if (opcode != 0 && opcode != 1) return res;

            int count = r.Bytes(1);
            if (count < 1 || count > 32) throw new TruncatedException("Input count");
            UserCommand old = (baseline == null) ? new UserCommand() : baseline.Clone();
            for (int idx = 0; idx < count; idx++)
            {
                UserCommand c = old.Clone();
                c.Time = (r.Bits(1) != 0) ? ((old.Time + (uint)r.Bytes(1)) & 0xFFFFFFFFu) : r.BytesU(4);
                if ((r.Bits(1) ^ (int)(key & 1)) == 0)
                {
                    if (r.Bits(3) != 7) throw new TruncatedException("Idle terminator");
                }
                else
                {
                    bool full = (r.Bits(1) ^ (int)(key & 1)) != 0;
                    uint firstKey = full ? key : (key ^ c.Time);
                    c.Buttons = (uint)(((int)old.Buttons & ~1) | ((r.Bits(1) ^ (int)(firstKey & 1)) & 1));
                    c.Pitch = r.Delta(old.Pitch, firstKey, 16, true) & 0xFFFF;
                    c.Yaw = r.Delta(old.Yaw, firstKey, 16, true) & 0xFFFF;
                    c.Move = r.Delta(old.Move & unchecked((int)0xFFFFFFFF), firstKey, 4, false) & 0xF;
                    if (full)
                    {
                        uint timed = key ^ c.Time;
                        c.Roll = r.Delta(old.Roll, timed, 16, true) & 0xFFFF;
                        c.Buttons = (uint)((((int)c.Buttons & 1) |
                            ((long)(r.Delta((int)(old.Buttons >> 1), timed, 29, false) << 1) & 0xFFFFFFFFL)) & 0xFFFFFFFFL);
                        c.Weapon = r.Delta(old.Weapon, timed, 11, false) & 0xFFFF;
                        c.Word24 = r.Delta(old.Word24, timed, 11, false) & 0xFFFF;
                        c.Word22 = r.Delta(old.Word22, timed, 11, false) & 0xFFFF;
                        if ((c.Buttons & 0x20000) != 0)
                            for (int j = 0; j < 3; j++) c.Extra[j] = r.Delta(old.Extra[j], timed, 8, true) & 0xFF;
                        if ((c.Buttons & 0x200000) != 0)
                            for (int j = 3; j < 5; j++) c.Extra[j] = r.Delta(old.Extra[j], timed, 8, true) & 0xFF;
                        if ((c.Buttons & 4) != 0)
                        {
                            c.PackedAngle = r.Delta(old.PackedAngle, timed, 16, true) & 0xFFFF;
                            c.Byte32 = r.Delta(old.Byte32, timed, 8, false) & 0xFF;
                            c.Word34 = r.Delta(old.Word34, timed, 11, false) & 0xFFFF;
                        }
                    }
                    if (r.Bits(3) != (full ? 5 : 2)) throw new TruncatedException("Input terminator");
                }
                res.Inputs.Add(c);
                old = c;
            }
            return res;
        }
    }
}
