// CODOL Combat Server v0.1 -- SHA-1 / HMAC-SHA1 (自实现, 零依赖)
// 移植自 REF_LOBBY_KIT/codol_crypto.py 所依赖的 CPython hashlib/hmac 语义。
using System;

namespace Codol.Combat.Crypto
{
    /// <summary>纯托管 SHA-1。与 System.Security.Cryptography.SHA1 输出逐字节一致。</summary>
    public static class Sha1
    {
        public const int DigestSize = 20;
        public const int BlockSize = 64;

        public static byte[] Hash(byte[] data)
        {
            return Hash(data, 0, data.Length);
        }

        public static byte[] Hash(byte[] data, int offset, int count)
        {
            uint h0 = 0x67452301u, h1 = 0xEFCDAB89u, h2 = 0x98BADCFEu, h3 = 0x10325476u, h4 = 0xC3D2E1F0u;
            // 消息 + 0x80 + 填充 + 8 字节大端位长
            long bits = (long)count * 8L;
            int rem = count % BlockSize;
            int padLen = (rem < 56) ? (56 - rem) : (120 - rem);
            int total = count + padLen + 8;
            byte[] buf = new byte[total];
            if (count > 0) Buffer.BlockCopy(data, offset, buf, 0, count);
            buf[count] = 0x80;
            for (int i = 0; i < 8; i++)
                buf[total - 1 - i] = (byte)((ulong)bits >> (8 * i));

            uint[] w = new uint[80];
            for (int blk = 0; blk < total; blk += BlockSize)
            {
                for (int i = 0; i < 16; i++)
                {
                    int p = blk + i * 4;
                    w[i] = ((uint)buf[p] << 24) | ((uint)buf[p + 1] << 16) | ((uint)buf[p + 2] << 8) | buf[p + 3];
                }
                for (int i = 16; i < 80; i++)
                    w[i] = Rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);

                uint a = h0, b = h1, c = h2, d = h3, e = h4;
                for (int i = 0; i < 80; i++)
                {
                    uint f, k;
                    if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
                    else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
                    else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
                    else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
                    uint t = Rotl(a, 5) + f + e + k + w[i];
                    e = d; d = c; c = Rotl(b, 30); b = a; a = t;
                }
                h0 += a; h1 += b; h2 += c; h3 += d; h4 += e;
            }
            byte[] out20 = new byte[20];
            WriteBe(out20, 0, h0); WriteBe(out20, 4, h1); WriteBe(out20, 8, h2); WriteBe(out20, 12, h3); WriteBe(out20, 16, h4);
            return out20;
        }

        private static void WriteBe(byte[] b, int o, uint v)
        {
            b[o] = (byte)(v >> 24); b[o + 1] = (byte)(v >> 16); b[o + 2] = (byte)(v >> 8); b[o + 3] = (byte)v;
        }

        private static uint Rotl(uint v, int n) { return (v << n) | (v >> (32 - n)); }
    }

    /// <summary>HMAC-SHA1，等价于 hmac.new(key, data, sha1).digest()。</summary>
    public static class HmacSha1
    {
        public static byte[] Compute(byte[] key, byte[] data)
        {
            return Compute(key, data, 0, data.Length);
        }

        public static byte[] Compute(byte[] key, byte[] data, int offset, int count)
        {
            if (key == null) key = new byte[0];
            byte[] k = key;
            if (k.Length > Sha1.BlockSize)
                k = Sha1.Hash(k);
            byte[] ipad = new byte[Sha1.BlockSize];
            byte[] opad = new byte[Sha1.BlockSize];
            for (int i = 0; i < Sha1.BlockSize; i++)
            {
                byte kb = (i < k.Length) ? k[i] : (byte)0;
                ipad[i] = (byte)(kb ^ 0x36);
                opad[i] = (byte)(kb ^ 0x5C);
            }
            byte[] inner = new byte[Sha1.BlockSize + count];
            Buffer.BlockCopy(ipad, 0, inner, 0, Sha1.BlockSize);
            if (count > 0) Buffer.BlockCopy(data, offset, inner, Sha1.BlockSize, count);
            byte[] ih = Sha1.Hash(inner);
            byte[] outer = new byte[Sha1.BlockSize + 20];
            Buffer.BlockCopy(opad, 0, outer, 0, Sha1.BlockSize);
            Buffer.BlockCopy(ih, 0, outer, Sha1.BlockSize, 20);
            return Sha1.Hash(outer);
        }

        /// <summary>HMAC-SHA1 的前 8 字节（协议里的 hmac8）。</summary>
        public static byte[] Compute8(byte[] key, byte[] data)
        {
            byte[] full = Compute(key, data);
            byte[] r = new byte[8];
            Buffer.BlockCopy(full, 0, r, 0, 8);
            return r;
        }

        public static byte[] Compute8(byte[] key, byte[] data, int offset, int count)
        {
            byte[] full = Compute(key, data, offset, count);
            byte[] r = new byte[8];
            Buffer.BlockCopy(full, 0, r, 0, 8);
            return r;
        }
    }
}
