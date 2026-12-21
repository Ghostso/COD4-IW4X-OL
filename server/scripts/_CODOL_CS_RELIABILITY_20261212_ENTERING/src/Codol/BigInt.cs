// CODOL Combat Server v0.1 -- 最小无符号大整数 (仅 P-224 ECDH 需要)
// 表示: uint[] 小端, 每个元素 32 位; 无符号、不可变操作、零依赖。
using System;

namespace Codol.Combat.Crypto
{
    public sealed class BigUint
    {
        private readonly uint[] _w;      // 小端, 无前导零 (允许全部为 0)

        private BigUint(uint[] words)
        {
            _w = words;
        }

        public static readonly BigUint Zero = new BigUint(new uint[] { 0 });
        public static readonly BigUint One = new BigUint(new uint[] { 1 });

        public static BigUint FromUInt(uint v) { return new BigUint(new uint[] { v }); }

        /// <summary>从字数组构造（小端），自动去前导零。供内部快路径使用。</summary>
        public static BigUint FromWords(uint[] words) { return new BigUint(Trim(words)); }

        public static BigUint FromHex(string hex)
        {
            hex = hex.TrimStart('0');
            if (hex.Length == 0) return Zero;
            int nWords = (hex.Length + 7) / 8;
            uint[] w = new uint[nWords];
            for (int i = 0; i < nWords; i++)
            {
                int end = hex.Length - i * 8;
                int start = Math.Max(0, end - 8);
                string part = hex.Substring(start, end - start);
                w[i] = Convert.ToUInt32(part, 16);
            }
            return new BigUint(Trim(w));
        }

        public static BigUint FromBytesBigEndian(byte[] be)
        {
            uint[] w = new uint[(be.Length + 3) / 4];
            for (int i = 0; i < be.Length; i++)
            {
                int byteFromEnd = be.Length - 1 - i;         // i=0 -> 最低字节
                int word = i / 4;
                int sh = (i % 4) * 8;
                w[word] |= (uint)be[byteFromEnd] << sh;
            }
            return new BigUint(Trim(w));
        }

        public byte[] ToBytesBigEndian(int size)
        {
            byte[] outB = new byte[size];
            for (int i = 0; i < size; i++)
            {
                int word = i / 4;
                int sh = (i % 4) * 8;
                uint wv = (word < _w.Length) ? _w[word] : 0u;
                outB[size - 1 - i] = (byte)(wv >> sh);
            }
            return outB;
        }

        public bool IsZero
        {
            get { return _w.Length == 0; }
        }

        /// <summary>最低 32 位字（Montgomery 用）。</summary>
        public uint LowWord { get { return (_w.Length == 0) ? 0u : _w[0]; } }

        /// <summary>第 i 个 32 位字（小端）。越界返回 0。</summary>
        public uint Word(int i) { return (i < _w.Length) ? _w[i] : 0u; }

        /// <summary>字数。</summary>
        public int WordCount { get { return _w.Length; } }

        public bool IsEven
        {
            get { return _w.Length == 0 || (_w[0] & 1u) == 0; }
        }

        public int BitLength
        {
            get
            {
                if (_w.Length == 0) return 0;
                int hi = _w.Length - 1;
                uint v = _w[hi];
                int b = 0;
                while (v != 0) { v >>= 1; b++; }
                return hi * 32 + b;
            }
        }

        public int TestBit(int i)
        {
            int word = i / 32, sh = i % 32;
            if (word >= _w.Length) return 0;
            return (int)((_w[word] >> sh) & 1u);
        }

        private static uint[] Trim(uint[] w)
        {
            int n = w.Length;
            while (n > 0 && w[n - 1] == 0) n--;
            uint[] r = new uint[n];
            Array.Copy(w, r, n);
            return r;
        }

        public static int Compare(BigUint a, BigUint b)
        {
            if (a._w.Length != b._w.Length) return a._w.Length < b._w.Length ? -1 : 1;
            for (int i = a._w.Length - 1; i >= 0; i--)
            {
                if (a._w[i] != b._w[i]) return a._w[i] < b._w[i] ? -1 : 1;
            }
            return 0;
        }

        public static BigUint Add(BigUint a, BigUint b)
        {
            int n = Math.Max(a._w.Length, b._w.Length);
            uint[] r = new uint[n + 1];
            ulong carry = 0;
            for (int i = 0; i < n; i++)
            {
                ulong s = carry;
                if (i < a._w.Length) s += a._w[i];
                if (i < b._w.Length) s += b._w[i];
                r[i] = (uint)s;
                carry = s >> 32;
            }
            r[n] = (uint)carry;
            return new BigUint(Trim(r));
        }

        /// <summary>a - b, 要求 a >= b（违反前置条件时结果按 2^32n 回绕，属调用方错误）。</summary>
        public static BigUint Sub(BigUint a, BigUint b)
        {
            if (Compare(a, b) < 0) throw new ArithmeticException("BigUint.Sub 前置条件 a>=b 被违反");
            uint[] r = new uint[a._w.Length];
            long borrow = 0;
            for (int i = 0; i < a._w.Length; i++)
            {
                long s = (long)a._w[i] - borrow - (i < b._w.Length ? b._w[i] : 0u);
                if (s < 0) { s += 0x100000000L; borrow = 1; } else borrow = 0;
                r[i] = (uint)s;
            }
            return new BigUint(Trim(r));
        }

        public static BigUint Mul(BigUint a, BigUint b)
        {
            if (a.IsZero || b.IsZero) return Zero;
            // ★ 缓冲必须容纳 (A+B) + 1 个字: 进位传播最多再前进一个字。
            //   旧写法只给 (A+B)+1，最后一个 carry 会写到越界索引（曾导致 EC 结果随机错误）。
            uint[] r = new uint[a._w.Length + b._w.Length + 2];
            for (int i = 0; i < a._w.Length; i++)
            {
                ulong carry = 0;
                ulong ai = a._w[i];
                for (int j = 0; j < b._w.Length; j++)
                {
                    ulong cur = r[i + j] + ai * b._w[j] + carry;
                    r[i + j] = (uint)cur;
                    carry = cur >> 32;
                }
                int k = i + b._w.Length;
                while (carry != 0 && k < r.Length)
                {
                    ulong cur = r[k] + carry;
                    r[k] = (uint)cur;
                    carry = cur >> 32;
                    k++;
                }
                if (carry != 0) throw new InvalidOperationException("BigUint.Mul 进位溢出（缓冲不足）");
            }
            return new BigUint(Trim(r));
        }

        public static BigUint Shl(BigUint a, int n)
        {
            if (n < 0) throw new ArgumentOutOfRangeException("n");
            if (a.IsZero) return Zero;
            int words = n / 32, bits = n % 32;
            uint[] r = new uint[a._w.Length + words + 1];
            if (bits == 0)
            {
                // ★ 必须单独处理: C# 的 <<32 是未定义行为（会退化为不移位）
                for (int i = 0; i < a._w.Length; i++) r[i + words] = a._w[i];
            }
            else
            {
                for (int i = 0; i < a._w.Length; i++)
                {
                    ulong v = (ulong)a._w[i] << bits;
                    r[i + words] |= (uint)v;
                    r[i + words + 1] |= (uint)(v >> 32);
                }
            }
            return new BigUint(Trim(r));
        }

        public static BigUint Shr(BigUint a, int n)
        {
            if (n < 0) throw new ArgumentOutOfRangeException("n");
            int words = n / 32, bits = n % 32;
            if (words >= a._w.Length) return Zero;
            int nOut = a._w.Length - words;
            uint[] r = new uint[nOut];
            for (int i = 0; i < nOut; i++)
            {
                uint v = a._w[i + words];
                if (bits != 0)
                {
                    v >>= bits;
                    if (i + words + 1 < a._w.Length)
                        v |= a._w[i + words + 1] << (32 - bits);
                }
                r[i] = v;
            }
            return new BigUint(Trim(r));
        }

        /// <summary>a * k（k 为 32 位）。</summary>
        public static BigUint MulSmall(BigUint a, uint k)
        {
            if (a.IsZero || k == 0) return Zero;
            uint[] r = new uint[a._w.Length + 1];
            ulong carry = 0;
            for (int i = 0; i < a._w.Length; i++)
            {
                ulong cur = (ulong)a._w[i] * k + carry;
                r[i] = (uint)cur;
                carry = cur >> 32;
            }
            r[a._w.Length] = (uint)carry;
            return new BigUint(Trim(r));
        }

        /// <summary>
        /// 取模。做法: 用一趟"二进制长除法"，但每次只在商位确定时做**一次**移位减法
        /// （k = m 与当前余数的位长差），而不是逐位尝试。
        /// 复杂度 O(words) 每轮，语言无关且无除法指令依赖。
        /// </summary>
        public static BigUint Mod(BigUint a, BigUint m)
        {
            if (m.IsZero) throw new DivideByZeroException();
            if (Compare(a, m) < 0) return a;
            if (m._w.Length == 1) return FromUInt(ModSmall(a, m._w[0]));
            // ★ 逐位长除法。不变式: 每步之后 r 恒在 [0, m)，因此减法永远满足 a >= b。
            //   （曾用"最大移位一次减"的近似，它在一般输入下会算出负数并破坏同余，已废弃。）
            BigUint r = Zero;
            for (int i = a.BitLength - 1; i >= 0; i--)
            {
                r = Shl(r, 1);
                if (a.TestBit(i) != 0) r = Add(r, One);
                if (Compare(r, m) >= 0) r = Sub(r, m);
            }
            return r;
        }

        /// <summary>单字取模（m 只有 32 位时使用）。</summary>
        private static uint ModSmall(BigUint a, uint m)
        {
            if (m == 0) throw new DivideByZeroException();
            ulong rem = 0;
            for (int i = a._w.Length - 1; i >= 0; i--)
                rem = ((rem << 32) | a._w[i]) % m;
            return (uint)rem;
        }

        /// <summary>模乘。</summary>
        public static BigUint MulMod(BigUint a, BigUint b, BigUint m)
        {
            return Mod(Mul(a, b), m);
        }

        /// <summary>模平方。</summary>
        public static BigUint SqrMod(BigUint a, BigUint m)
        {
            return Mod(Mul(a, a), m);
        }

        /// <summary>
        /// 模逆（扩展欧几里得），要求 gcd(a,m)=1。
        /// 全程在 [0,m) 内做减法以满足大整数无符号表示：t - q*newT 若为负则加 m 回正。
        /// 因为每一步都已对 m 取模，(t + m - (q*newT mod m) mod m) 与真实值同余。
        /// </summary>
        public static BigUint ModInverse(BigUint a, BigUint m)
        {
            BigUint u = Mod(a, m);
            if (u.IsZero) throw new ArithmeticException("not invertible (a == 0)");
            BigUint v = m;
            BigUint x1 = One, x2 = Zero;
            while (!u.IsZero && !v.IsZero)
            {
                while (u.IsEven) { u = Shr(u, 1); x1 = HalfMod(x1, m); }
                while (v.IsEven) { v = Shr(v, 1); x2 = HalfMod(x2, m); }
                if (Compare(u, v) >= 0)
                {
                    u = Sub(u, v);
                    x1 = SubMod(x1, x2, m);
                }
                else
                {
                    v = Sub(v, u);
                    x2 = SubMod(x2, x1, m);
                }
            }
            if (Compare(u, One) == 0) return Mod(x1, m);
            if (Compare(v, One) == 0) return Mod(x2, m);
            throw new ArithmeticException("not invertible (gcd != 1)");
        }

        /// <summary>x/2 mod m（m 为奇数时等价于 (x + m)/2 当 x 为奇）。</summary>
        private static BigUint HalfMod(BigUint x, BigUint m)
        {
            if (x.IsEven) return Shr(x, 1);
            return Shr(Add(x, m), 1);
        }

        /// <summary>(a - b) mod m，全程非负（公开别名，供曲线运算使用）。</summary>
        public static BigUint ModSub(BigUint a, BigUint b, BigUint m)
        {
            BigUint r = SubMod(a, b, m);
            return Compare(r, m) >= 0 ? Sub(r, m) : r;
        }

        /// <summary>(a - b) mod m，全程非负。</summary>
        private static BigUint SubMod(BigUint a, BigUint b, BigUint m)
        {
            if (Compare(a, b) >= 0) return Sub(a, b);
            return Sub(m, Sub(b, a));
        }

        // ============================================================ Montgomery
        /// <summary>
        /// Montgomery 模乘: 返回 a * b * R^-1 mod m（R = 2^32n，n = m 的字数）。
        /// 输入 a/b 必须是**Montgomery 域**中的值；连续做 MontMul 即可完成模幂，
        /// 无需任何除法。这是 P-224 标量乘法性能的关键（朴素长除法约慢 4 个数量级）。
        /// </summary>
        public static BigUint MontMul(BigUint a, BigUint b, BigUint m, uint mInv32, int n)
        {
            uint[] A = Normalize(a, n);
            uint[] B = Normalize(b, n);
            uint[] T = new uint[2 * n + 1];

            // 1) T = A * B
            for (int i = 0; i < n; i++)
            {
                ulong carry = 0;
                ulong ai = A[i];
                if (ai == 0) continue;
                for (int j = 0; j < n; j++)
                {
                    ulong cur = (ulong)T[i + j] + ai * B[j] + carry;
                    T[i + j] = (uint)cur;
                    carry = cur >> 32;
                }
                int k = i + n;
                while (carry != 0)
                {
                    ulong cur = (ulong)T[k] + carry;
                    T[k] = (uint)cur;
                    carry = cur >> 32;
                    k++;
                }
            }
            if (m._w.Length != n) throw new ArgumentException("modulus word count mismatch");
            uint[] M = Normalize(m, n);

            // 2) Montgomery 约减
            for (int i = 0; i < n; i++)
            {
                uint mm = unchecked(T[i] * mInv32);
                ulong carry = 0;
                for (int j = 0; j < n; j++)
                {
                    ulong cur = (ulong)T[i + j] + (ulong)mm * M[j] + carry;
                    T[i + j] = (uint)cur;
                    carry = cur >> 32;
                }
                int k = i + n;
                while (carry != 0)
                {
                    ulong cur = (ulong)T[k] + carry;
                    T[k] = (uint)cur;
                    carry = cur >> 32;
                    k++;
                }
            }

            // 3) 结果在 [0, 2m)，最多减一次
            uint[] r = new uint[n + 1];
            Array.Copy(T, n, r, 0, n + 1);
            BigUint result = new BigUint(Trim(r));
            if (Compare(result, m) >= 0) result = Sub(result, m);
            return result;
        }

        /// <summary>把值补零/截断到恰好 n 个字（Montgomery 内部使用）。</summary>
        private static uint[] Normalize(BigUint v, int n)
        {
            uint[] r = new uint[n];
            for (int i = 0; i < n && i < v._w.Length; i++) r[i] = v._w[i];
            return r;
        }

        /// <summary>整除 + 余数。</summary>
        public static BigUint DivMod(BigUint a, BigUint b, out BigUint rem)
        {
            if (b.IsZero) throw new DivideByZeroException();
            if (Compare(a, b) < 0) { rem = a; return Zero; }
            BigUint q = Zero, r = Zero;
            for (int i = a.BitLength - 1; i >= 0; i--)
            {
                r = Shl(r, 1);
                if (a.TestBit(i) != 0) r = Add(r, One);
                if (Compare(r, b) >= 0)
                {
                    r = Sub(r, b);
                    q = Add(q, Shl(One, i));
                }
            }
            rem = r;
            return q;
        }
    }
}
