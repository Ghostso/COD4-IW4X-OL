// CODOL Combat Server v0.1 -- 位流读回器（测试用）
//
// 用途: 对 BitWriter 写出的位流做**独立读回**，用来证明 index-skip 编码本身是可逆的
//       （而不是"生成器自己说自己对"）。
//
// 读法复刻 BitWriter 的游标规则: 位指针在字节对齐时跳过已由 Bytes() 写入的原始字节
// （Bit = Cursor * 8），因此它读的是与生成器完全相同的交错布局。
using System;
using System.Collections.Generic;

namespace Codol.Combat.Codol
{
    public sealed class BitReader
    {
        private readonly byte[] _d;
        private readonly int _limitBits;
        public int Cursor;
        public int Bit;

        public BitReader(byte[] data, int limitBits)
        {
            _d = data;
            _limitBits = limitBits;
            Cursor = 0;
            Bit = 0;
        }

        public bool AtEnd { get { return Bit >= _limitBits; } }

        public int ReadBits(int n)
        {
            int v = 0;
            for (int i = 0; i < n; i++)
            {
                if ((Bit & 7) == 0)
                {
                    if (Cursor >= _d.Length) throw new InvalidOperationException("位流耗尽");
                    Bit = Cursor * 8;
                    Cursor++;
                }
                if (Bit >= _limitBits) throw new InvalidOperationException("超出位长");
                v |= ((_d[Bit >> 3] >> (Bit & 7)) & 1) << i;
                Bit++;
            }
            return v;
        }

        /// <summary>读一个 index-skip 标记并返回字段索引；读不动返回 -1。</summary>
        public int ReadIndexSkip()
        {
            int prev = (Cursor == 0 && Bit == 0) ? -1 : _lastIndex;
            int b;
            try { b = ReadBits(1); } catch (InvalidOperationException) { return -1; }
            int skip;
            if (b == 1)
            {
                skip = 0;
            }
            else
            {
                skip = 0;
                for (int guard = 0; guard < 64; guard++)
                {
                    int nib;
                    try { nib = ReadBits(4); } catch (InvalidOperationException) { return -1; }
                    skip += nib;
                    if (nib != 15) break;
                }
            }
            int idx = prev + 1 + skip;
            _lastIndex = idx;
            return idx;
        }

        private int _lastIndex = -1;
    }
}
