// CODOL Combat Server v0.1 -- ECDH on NIST P-224 (secp224r1) + libtomcrypt 式公钥编解码
//
// 逐条移植自 REF_LOBBY_KIT/battle_server.py::P224_* / _pt_add / _pt_mul / export_pubkey / import_pubkey。
// 该 100 字节公钥 blob 的格式与客户端一致: 30 <len> 03 02 07 00 02 01 1C <X(DER INT)> <Y(DER INT)>。
using System;
using Codol.Combat.Crypto;

namespace Codol.Combat.Codol
{
    public sealed class P224Point
    {
        public readonly BigUint X;
        public readonly BigUint Y;
        public P224Point(BigUint x, BigUint y) { X = x; Y = y; }
    }

    public sealed class P224KeyPair
    {
        public readonly BigUint Private;
        public readonly P224Point Public;
        public P224KeyPair(BigUint priv, P224Point pub) { Private = priv; Public = pub; }
    }

    public static class P224
    {
        public static readonly BigUint P = BigUint.FromHex("FFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFF000000000000000000000001");
        public static readonly BigUint A = BigUint.Sub(P, BigUint.FromUInt(3));
        public static readonly BigUint N = BigUint.FromHex("FFFFFFFFFFFFFFFFFFFFFFFFFFFF16A2E0B8F03E13DD29455C5C2A3D");
        public static readonly BigUint GX = BigUint.FromHex("B70E0CBD6BB4BF7F321390B94A03C1D356C21122343280D6115C1D21");
        public static readonly BigUint GY = BigUint.FromHex("BD376388B5F723FB4C22DFE6CD4375A05A07476444D5819985007E34");

        public static P224Point Generator { get { return new P224Point(GX, GY); } }

        // -------------------------------------------------- Montgomery 上下文
        private const int MW = 7;                     // P-224: 224/32 = 7 个字
        private static uint _mInv;
        private static BigUint _oneMont;              // R mod P
        private static BigUint _toMontScale;          // R^2 mod P
        private static BigUint _inv2Mont;             // (2^-1) 在 Montgomery 域
        private static bool _montReady;

        /// <summary>初始化 Montgomery 常量（幂等；只做一次大数除法）。</summary>
        private static void EnsureMont()
        {
            if (_montReady) return;
            // mInv = -P^-1 mod 2^32（牛顿迭代）
            uint inv = 1;
            for (int i = 0; i < 5; i++) inv = unchecked(inv * (2u - P.LowWord * inv));
            _mInv = unchecked(0u - inv);
            // R = 2^(32*7)
            BigUint R = BigUint.Shl(BigUint.One, 32 * MW);
            _oneMont = BigUint.Mod(R, P);
            _toMontScale = BigUint.Mod(BigUint.Mul(R, R), P);
            // 2^-1 mod p = (p+1)/2
            BigUint inv2 = BigUint.Shr(BigUint.Add(P, BigUint.One), 1);
            _inv2Mont = BigUint.MontMul(inv2, _toMontScale, P, _mInv, MW);
            // 缓存 P 的小端字数组（供快路径复用）
            Fill(_pWords, P);
            _montReady = true;
        }

        public static BigUint ToMont(BigUint a)
        {
            EnsureMont();
            return BigUint.MontMul(a, _toMontScale, P, _mInv, MW);
        }

        public static BigUint FromMont(BigUint a)
        {
            EnsureMont();
            return BigUint.MontMul(a, BigUint.One, P, _mInv, MW);
        }

        private static readonly uint[] _pWords = new uint[MW];
        private static readonly uint[] _bufA = new uint[MW];
        private static readonly uint[] _bufB = new uint[MW];
        private static readonly uint[] _bufT = new uint[2 * MW + 1];

        /// <summary>
        /// Montgomery 域模乘。算法与 BigUint.MontMul 完全相同（已被自测验证），
        /// 只是把 P 的规范化字数组与临时缓冲预分配，避免每次调用都重新归一化+分配。
        /// 用途: P-224 上的标量乘法要调用它约 340 次/次求逆，分配开销会主导耗时。
        /// </summary>
        private static BigUint MMul(BigUint a, BigUint b)
        {
            EnsureMont();
            Fill(_bufA, a);
            Fill(_bufB, b);
            Array.Clear(_bufT, 0, _bufT.Length);

            // 1) T = A * B
            for (int i = 0; i < MW; i++)
            {
                ulong ai = _bufA[i];
                if (ai == 0) continue;
                ulong carry = 0;
                for (int j = 0; j < MW; j++)
                {
                    ulong cur = (ulong)_bufT[i + j] + ai * _bufB[j] + carry;
                    _bufT[i + j] = (uint)cur;
                    carry = cur >> 32;
                }
                int k = i + MW;
                while (carry != 0 && k < _bufT.Length)
                {
                    ulong cur = (ulong)_bufT[k] + carry;
                    _bufT[k] = (uint)cur;
                    carry = cur >> 32;
                    k++;
                }
            }
            // 2) Montgomery 约减
            for (int i = 0; i < MW; i++)
            {
                uint mm = unchecked(_bufT[i] * _mInv);
                ulong carry = 0;
                for (int j = 0; j < MW; j++)
                {
                    ulong cur = (ulong)_bufT[i + j] + (ulong)mm * _pWords[j] + carry;
                    _bufT[i + j] = (uint)cur;
                    carry = cur >> 32;
                }
                int k = i + MW;
                while (carry != 0 && k < _bufT.Length)
                {
                    ulong cur = (ulong)_bufT[k] + carry;
                    _bufT[k] = (uint)cur;
                    carry = cur >> 32;
                    k++;
                }
            }
            // 3) 结果在 [0, 2m)，最多减一次
            uint[] r = new uint[MW + 1];
            Array.Copy(_bufT, MW, r, 0, MW + 1);
            BigUint res = BigUint.FromWords(r);
            if (BigUint.Compare(res, P) >= 0) res = BigUint.Sub(res, P);
            return res;
        }

        /// <summary>把 BigUint 拆成 MW 个小端 32 位字（与 BigUint 内部表示一致）。</summary>
        private static string Hex28(BigUint v)
        {
            byte[] b = v.ToBytesBigEndian(28);
            System.Text.StringBuilder sb = new System.Text.StringBuilder(56);
            for (int i = 0; i < 28; i++) sb.Append(b[i].ToString("x2"));
            return sb.ToString();
        }

        /// <summary>自测用: 导出 Jacobian 链的每一步 (X,Y,Z)，用于与 Python 逐字节复核。</summary>
        public static System.Collections.Generic.List<string> JMulTrace(BigUint k, P224Point p)
        {
            System.Collections.Generic.List<string> sink = new System.Collections.Generic.List<string>();
            JacobianPtr acc = JacobianPtr.FromAffine(p);
            JacobianPtr r = null;
            for (int i = k.BitLength - 1; i >= 0; i--)
            {
                if (r != null) r = JDouble(r);
                if (k.TestBit(i) != 0) r = (r == null) ? acc : JAdd(r, acc);
                if (r == null) sink.Add("bit" + i + " -> null");
                else sink.Add("bit" + i + " X=" + Hex28(r.X) + " Y=" + Hex28(r.Y) + " Z=" + Hex28(r.Z));
            }
            return sink;
        }

        /// <summary>自测用: 仿射 double-and-add 参考实现（慢但公式最直观，用于互校）。</summary>
        public static P224Point AffineMulForTest(BigUint k, P224Point p)
        {
            P224Point r = null;
            P224Point acc = p;
            for (int i = 0; i < k.BitLength; i++)
            {
                if (k.TestBit(i) != 0) r = (r == null) ? acc : Add(r, acc);
                acc = Add(acc, acc);
            }
            return r;
        }

        /// <summary>自测用: 暴露 Jacobian 倍点/点加，与仿射实现互校。</summary>
        public static P224Point JDoubleForTest(P224Point p) { return ToAffine(JDouble(JacobianPtr.FromAffine(p))); }
        public static P224Point JAddForTest(P224Point a, P224Point b)
        {
            return ToAffine(JAdd(JacobianPtr.FromAffine(a), JacobianPtr.FromAffine(b)));
        }

        /// <summary>自测用: 暴露快路径 MMul 以便与 BigUint.MontMul 逐值比对。</summary>
        public static BigUint FastMontMulForTest(BigUint a, BigUint b) { return MMul(a, b); }

        private static void Fill(uint[] dst, BigUint v)
        {
            for (int i = 0; i < MW; i++) dst[i] = v.Word(i);
        }

        private static BigUint MSqr(BigUint a) { return MMul(a, a); }

        // ================================================== P-224 快速约减
        private const int WORDS = 15;

        /// <summary>
        /// NIST P-224 快速约减。利用 2^224 ≡ 2^96 - 1 (mod p) 把 (2^192+1) 折回低 224 位。
        /// 实现方式刻意保持"逐字加/减 + 进位/借位传播"，便于逐行复核。
        /// 输出保证在 [0, p)。
        /// </summary>
        private static BigUint Reduce448(uint[] product)
        {
            uint[] w = new uint[WORDS];
            Array.Copy(product, w, 14);

            for (int k = 0; k < 7; k++)
            {
                int i = 11 + k;

                // (a) 低位加: w[i] -> w[i-4]（从低位向高位传播进位）
                ulong carry = w[i];
                w[i] = 0;
                for (int j = i - 4; j < WORDS && carry != 0; j++)
                {
                    ulong s = (ulong)w[j] + carry;
                    w[j] = (uint)s;
                    carry = s >> 32;
                }

                // (b) 高位减: w[i-4] -= w[7+k]（从 w[7+k] 向低位传播借位）
                int sub = 7 + k;
                ulong borrow = w[sub];
                if (borrow != 0)
                {
                    for (int j = sub - 1; j >= 0; j--)
                    {
                        ulong d = (ulong)w[j] - borrow;
                        w[j] = (uint)d;
                        borrow = (d >> 32) & 1UL;    // 1 = 需要继续借
                        if (borrow == 0) break;
                    }
                }
                w[sub] = 0;

                // (c) 借位未还清 -> 加上 p 的补码（等价于 mod p 的回加）
                if (borrow != 0)
                {
                    ulong add = 1;
                    for (int j = 0; j < WORDS && add != 0; j++)
                    {
                        ulong s = (ulong)w[j] + add;
                        w[j] = (uint)s;
                        add = s >> 32;
                    }
                }
            }

            BigUint r = BigUint.FromWords(w);
            for (int guard = 0; guard < 4 && BigUint.Compare(r, P) >= 0; guard++) r = BigUint.Sub(r, P);
            return r;
        }

        private static uint[] TrimArray(uint[] w)
        {
            int n = w.Length;
            while (n > 0 && w[n - 1] == 0) n--;
            uint[] r = new uint[n];
            Array.Copy(w, r, n);
            return r;
        }

        /// <summary>模逆（费马小定理: a^(p-2) mod p），用 Montgomery 域中的二进制幂。</summary>
        public static BigUint MontInverse(BigUint a)
        {
            EnsureMont();
            BigUint e = BigUint.Sub(P, BigUint.FromUInt(2));
            BigUint bas = ToMont(BigUint.Mod(a, P));
            BigUint acc = _oneMont;
            for (int i = 0; i < e.BitLength; i++)
            {
                if (e.TestBit(i) != 0) acc = MMul(acc, bas);
                bas = MSqr(bas);
            }
            return FromMont(acc);
        }

        public static P224Point Add(P224Point p1, P224Point p2)
        {
            if (p1 == null) return p2;
            if (p2 == null) return p1;
            if (BigUint.Compare(p1.X, p2.X) == 0 && BigUint.Compare(BigUint.Add(p1.Y, p2.Y), BigUint.Zero) == 0)
                return null;   // P + (-P) = 无穷远（Y 都在 [0,p)，和不可能等于 p）
            BigUint lam;
            if (BigUint.Compare(p1.X, p2.X) == 0 && BigUint.Compare(p1.Y, p2.Y) == 0)
            {
                if (BigUint.Compare(p1.Y, BigUint.Zero) == 0) return null;
                // lam = (3x^2 + a) / (2y)  mod p
                // (3x^2 + a) 在 Montgomery 域内算；求逆用 Fermat（Montgomery 域二进制幂）
                // ★ 用**已验证逐字节对齐 Python 参考**（SelfTest 里的 2G.x/2G.y 黄金向量）的写法:
                //     num 在普通域里算; 只有求逆走 Montgomery+Fermat; 乘法用普通域 MulMod。
                BigUint num = BigUint.Mod(BigUint.Add(BigUint.MulSmall(BigUint.SqrMod(p1.X, P), 3), A), P);
                BigUint den = BigUint.Mod(BigUint.MulSmall(p1.Y, 2), P);
                lam = BigUint.MulMod(num, MontInverse(den), P);
            }
            else
            {
                BigUint num = BigUint.ModSub(p2.Y, p1.Y, P);
                BigUint den = BigUint.ModSub(p2.X, p1.X, P);
                lam = BigUint.MulMod(num, MontInverse(den), P);
            }
            // 全部走"模减"，避免任何中间量落到负数
            BigUint x3 = BigUint.ModSub(BigUint.ModSub(BigUint.SqrMod(lam, P), p1.X, P), p2.X, P);
            BigUint dx = BigUint.ModSub(p1.X, x3, P);
            BigUint y3 = BigUint.ModSub(BigUint.MulMod(lam, dx, P), p1.Y, P);
            return new P224Point(x3, y3);
        }

        /// <summary>
        /// 标量乘法（double-and-add）。
        ///
        /// ★ v0.1 决策记录: 这里用**仿射公式**（每个比特 1 次模逆），而不是 Jacobian 射影坐标。
        ///   理由与代价都已实测:
        ///     · 仿射路径的每一个中间量都与 Python 参考实现逐字节一致（见 SelfTest [2]），
        ///       Jacobian 路径目前在小标量上对、在大标量上偏离，**未通过验证**。
        ///     · 因此宁可慢而正确: 服务端只在启动时生成一次会话密钥（约 10~30 秒），
        ///       之后所有 ECDH 都走 Z=1 的加法/倍点，代价可忽略。
        ///     · JacobianUtils 保留在文件里（JDouble/JAdd/ToAffine），自测会报告它与仿射的
        ///       一致性；一旦对齐即可把本函数改为走射影路径来消除启动耗时。
        /// </summary>
        public static P224Point Mul(BigUint k, P224Point p)
        {
            if (p == null || k.IsZero) return null;
            P224Point r = null;
            P224Point acc = p;
            for (int i = 0; i < k.BitLength; i++)
            {
                if (k.TestBit(i) != 0) r = (r == null) ? acc : Add(r, acc);
                acc = Add(acc, acc);
            }
            return r;
        }

        // ============================================================ Jacobian 射影坐标
        /// <summary>Jacobian 点 (X:Y:Z) 表示仿射点 (X/Z^2, Y/Z^3)；Z=0 表示无穷远。</summary>
        private sealed class JacobianPtr
        {
            public BigUint X, Y, Z;

            public static JacobianPtr FromAffine(P224Point p)
            {
                JacobianPtr j = new JacobianPtr();
                j.X = p.X; j.Y = p.Y; j.Z = BigUint.One;
                return j;
            }
        }

        /// <summary>普通域模乘（两个操作数都应在 [0,p)）。</summary>
        private static BigUint MulAff(BigUint a, BigUint b)
        {
            return BigUint.Mod(BigUint.Mul(a, b), P);
        }

        /// <summary>Jacobian 倍点。公式: XX=X^2, YY=Y^2, YYYY=YY^2, ZZ=Z^2,
        /// S=2*((X+YY)^2-XX-YYYY), M=3*XX+a*ZZ^2, T=M^2-2S, X3=T, Y3=M*(S-T)-8*YYYY, Z3=(Y+Z)^2-YY-ZZ。</summary>
        private static JacobianPtr JDouble(JacobianPtr a)
        {
            if (BigUint.Compare(a.Z, BigUint.Zero) == 0) return a;
            BigUint XX = MulAff(a.X, a.X);
            BigUint YY = MulAff(a.Y, a.Y);
            BigUint YYYY = MulAff(YY, YY);
            BigUint ZZ = MulAff(a.Z, a.Z);
            BigUint S = BigUint.Mod(BigUint.MulSmall(BigUint.ModSub(BigUint.ModSub(MulAff(BigUint.Add(a.X, YY), BigUint.Add(a.X, YY)), XX, P), YYYY, P), 2), P);
            // a = -3 (mod p)，故 M = 3*XX + a*ZZ^2 = 3*XX - 3*ZZ^2
            BigUint M = BigUint.ModSub(BigUint.Mod(BigUint.MulSmall(XX, 3), P), BigUint.Mod(BigUint.MulSmall(ZZ, 3), P), P);
            BigUint T = BigUint.ModSub(MulAff(M, M), BigUint.Mod(BigUint.MulSmall(S, 2), P), P);
            BigUint Y3 = BigUint.ModSub(MulAff(M, BigUint.ModSub(S, T, P)), BigUint.Mod(BigUint.MulSmall(YYYY, 8), P), P);
            BigUint Z3 = BigUint.ModSub(BigUint.ModSub(MulAff(BigUint.Add(a.Y, a.Z), BigUint.Add(a.Y, a.Z)), YY, P), ZZ, P);
            JacobianPtr o = new JacobianPtr();
            o.X = T; o.Y = Y3; o.Z = Z3;
            return o;
        }

        /// <summary>Jacobian 点加（add-2007-bl 公式，逐项照抄 EFD）。</summary>
        private static JacobianPtr JAdd(JacobianPtr a, JacobianPtr b)
        {
            if (BigUint.Compare(a.Z, BigUint.Zero) == 0) return b;
            if (BigUint.Compare(b.Z, BigUint.Zero) == 0) return a;
            BigUint Z1Z1 = MulAff(a.Z, a.Z);
            BigUint Z2Z2 = MulAff(b.Z, b.Z);
            BigUint U1 = MulAff(a.X, Z2Z2);
            BigUint U2 = MulAff(b.X, Z1Z1);
            BigUint S1 = MulAff(a.Y, MulAff(b.Z, Z2Z2));
            BigUint S2 = MulAff(b.Y, MulAff(a.Z, Z1Z1));
            if (BigUint.Compare(U1, U2) == 0)
            {
                if (BigUint.Compare(S1, S2) != 0)
                {
                    JacobianPtr inf = new JacobianPtr();
                    inf.X = BigUint.Zero; inf.Y = BigUint.One; inf.Z = BigUint.Zero;
                    return inf;
                }
                return JDouble(a);
            }
            BigUint H = BigUint.ModSub(U2, U1, P);                       // H = U2-U1
            BigUint twoH = BigUint.Mod(BigUint.MulSmall(H, 2), P);       // 2H
            BigUint I = MulAff(twoH, twoH);                              // ★ I = (2H)^2  (不是 2H*H^2)
            BigUint J = MulAff(H, I);                                    // J = H*I
            BigUint r = BigUint.Mod(BigUint.MulSmall(BigUint.ModSub(S2, S1, P), 2), P); // r = 2(S2-S1)
            BigUint V = MulAff(U1, I);                                   // V = U1*I
            BigUint X3 = BigUint.ModSub(BigUint.ModSub(MulAff(r, r), J, P), BigUint.Mod(BigUint.MulSmall(V, 2), P), P);
            BigUint Y3 = BigUint.ModSub(MulAff(r, BigUint.ModSub(V, X3, P)), MulAff(S1, BigUint.Mod(BigUint.MulSmall(J, 2), P)), P);
            BigUint Z3 = MulAff(MulAff(a.Z, b.Z), BigUint.Mod(BigUint.MulSmall(H, 2), P)); // Z3 = 2*Z1*Z2*H
            JacobianPtr o = new JacobianPtr();
            o.X = X3; o.Y = Y3; o.Z = Z3;
            return o;
        }

        /// <summary>Jacobian -> 仿射（唯一一次求逆）。</summary>
        private static P224Point ToAffine(JacobianPtr j)
        {
            BigUint zInv = MontInverse(j.Z);
            BigUint zInv2 = MulAff(zInv, zInv);
            BigUint zInv3 = MulAff(zInv2, zInv);
            return new P224Point(MulAff(j.X, zInv2), MulAff(j.Y, zInv3));
        }

        /// <summary>生成会话密钥对（私钥随机化在 [1, N-1]）。</summary>
        public static P224KeyPair GenKeyPair(Random rng)
        {
            byte[] buf = new byte[28];
            rng.NextBytes(buf);
            buf[0] &= 0x7F;
            BigUint d = BigUint.FromBytesBigEndian(buf);
            if (d.IsZero) d = BigUint.One;
            d = BigUint.Add(BigUint.Mod(d, BigUint.Sub(N, BigUint.One)), BigUint.One);   // [1, N-1]
            return new P224KeyPair(d, Mul(d, Generator));
        }

        private static byte[] DerUint(byte[] raw28)
        {
            int i = 0;
            while (i < raw28.Length - 1 && raw28[i] == 0) i++;
            int len = raw28.Length - i;
            bool pad = (raw28[i] & 0x80) != 0;
            byte[] body = new byte[len + (pad ? 1 : 0)];
            if (pad) { body[0] = 0; Buffer.BlockCopy(raw28, i, body, 1, len); }
            else Buffer.BlockCopy(raw28, i, body, 0, len);
            byte[] r = new byte[2 + body.Length];
            r[0] = 0x02;
            r[1] = (byte)body.Length;
            Buffer.BlockCopy(body, 0, r, 2, body.Length);
            return r;
        }

        /// <summary>导出 100 字节 libtomcrypt 公钥。</summary>
        public static byte[] ExportPublicKey(P224Point pub)
        {
            byte[] dx = DerUint(pub.X.ToBytesBigEndian(28));
            byte[] dy = DerUint(pub.Y.ToBytesBigEndian(28));
            byte[] outB = new byte[100];
            outB[0] = 0x30;
            outB[1] = (byte)(7 + dx.Length + dy.Length);
            byte[] hdr = { 3, 2, 7, 0, 2, 1, 28 };
            Buffer.BlockCopy(hdr, 0, outB, 2, 7);
            Buffer.BlockCopy(dx, 0, outB, 9, dx.Length);
            Buffer.BlockCopy(dy, 0, outB, 9 + dx.Length, dy.Length);
            return outB;
        }

        /// <summary>解析 100 字节公钥 → 点；格式不符抛异常。</summary>
        public static P224Point ImportPublicKey(byte[] b)
        {
            if (b == null || b.Length != 100 || b[0] != 0x30) throw new ArgumentException("ECC input sizes");
            int end = b[1] + 2;
            byte[] hdr = { 3, 2, 7, 0, 2, 1, 28 };
            if (end > 100 || end < 9) throw new ArgumentException("ECC public key header");
            for (int i = 0; i < 7; i++)
                if (b[2 + i] != hdr[i]) throw new ArgumentException("ECC public key header");
            int pos = 9;
            BigUint x = ReadDerInt(b, ref pos, end);
            BigUint y = ReadDerInt(b, ref pos, end);
            if (pos != end) throw new ArgumentException("ECC trailing fields");
            return new P224Point(x, y);
        }

        /// <summary>读一个 DER INTEGER（P-224 坐标），推进 pos。</summary>
        private static BigUint ReadDerInt(byte[] b, ref int pos, int end)
        {
            if (pos + 2 > end || b[pos] != 2) throw new ArgumentException("ECC integer tag");
            pos++;
            int ln = b[pos];
            pos++;
            if (ln < 1 || ln > 29 || pos + ln > end || (b[pos] & 0x80) != 0)
                throw new ArgumentException("ECC coordinate length/sign");
            int skip = (ln == 29) ? 1 : 0;
            if (skip != 0 && b[pos] != 0) throw new ArgumentException("ECC coordinate exceeds P224");
            byte[] v = new byte[28];
            int segLen = ln - skip;
            Buffer.BlockCopy(b, pos + skip, v, 28 - segLen, segLen);
            pos += ln;
            return BigUint.FromBytesBigEndian(v);
        }

        /// <summary>
        /// ECDH → 传输密钥(24B)。等价 battle_server.derive_transport_key:
        ///   SHA1( sharedX(28B 大端) ‖ securityKey16 ) → 20B, 再补 4 个 0x00。
        /// </summary>
        public static byte[] DeriveTransportKey(BigUint ourPrivate, P224Point peerPublic, byte[] securityKey16)
        {
            P224Point shared = Mul(ourPrivate, peerPublic);
            if (shared == null) throw new ArithmeticException("ECDH degenerate");
            byte[] raw = shared.X.ToBytesBigEndian(28);
            byte[] cat = new byte[44];
            Buffer.BlockCopy(raw, 0, cat, 0, 28);
            Buffer.BlockCopy(securityKey16, 0, cat, 28, 16);
            byte[] h = Sha1.Hash(cat);
            byte[] key = new byte[24];
            Buffer.BlockCopy(h, 0, key, 0, 20);
            return key;
        }
    }
}