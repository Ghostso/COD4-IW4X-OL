// CODOL Combat Server v0.1 -- AES-128 (ECB block + CODOL keystream) 自实现, 零依赖
//
// 依据 REF_LOBBY_KIT/battle_server.py::_keystream_xor / codol_crypto.py::_expand_key/_encrypt_block。
// 说明: 只用到 AES-128 的**正变换**（keystream 生成），不需要解密，故不实现 _decrypt_block。
//       与 FIPS-197 向量逐字节对齐（见 tests/SelfTest.cs 的 AES-128 KAT）。
using System;

namespace Codol.Combat.Crypto
{
    public sealed class Aes128
    {
        private readonly uint[] _rk = new uint[44];   // 11 轮 × 4 字

        private static readonly byte[] SBox = BuildSBox();
        private static readonly byte[] RCon = { 0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80, 0x1B, 0x36 };

        public Aes128(byte[] key16)
        {
            if (key16 == null || key16.Length != 16)
                throw new ArgumentException("AES-128 key must be 16 bytes");
            ExpandKey(key16);
        }

        private static byte[] BuildSBox()
        {
            byte[] sbox = new byte[256];
            byte p = 1, q = 1;
            // do { ... } while (p != 1)  -- 与 Python 版同构
            bool first = true;
            while (first || p != 1)
            {
                first = false;
                p = (byte)(p ^ ((p << 1) & 0xFF) ^ ((p & 0x80) != 0 ? 0x1B : 0));
                p = (byte)(p & 0xFF);
                q = (byte)(q ^ ((q << 1) & 0xFF));
                q = (byte)(q ^ ((q << 2) & 0xFF));
                q = (byte)(q ^ ((q << 4) & 0xFF));
                if ((q & 0x80) != 0) q ^= 0x09;
                byte x = q;
                x ^= Rotl8(q, 1);
                x ^= Rotl8(q, 2);
                x ^= Rotl8(q, 3);
                x ^= Rotl8(q, 4);
                sbox[p] = (byte)((x ^ 0x63) & 0xFF);
            }
            sbox[0] = 0x63;
            return sbox;
        }

        private static byte Rotl8(byte v, int s) { return (byte)(((v << s) | (v >> (8 - s))) & 0xFF); }

        private void ExpandKey(byte[] key)
        {
            byte[] w = new byte[176];
            Buffer.BlockCopy(key, 0, w, 0, 16);
            for (int i = 4; i < 44; i++)
            {
                byte t0 = w[(i - 1) * 4 + 0], t1 = w[(i - 1) * 4 + 1], t2 = w[(i - 1) * 4 + 2], t3 = w[(i - 1) * 4 + 3];
                if (i % 4 == 0)
                {
                    // RotWord + SubWord + Rcon
                    byte a = t0;
                    t0 = (byte)(SBox[t1] ^ RCon[i / 4 - 1]);
                    t1 = SBox[t2];
                    t2 = SBox[t3];
                    t3 = SBox[a];
                }
                w[i * 4 + 0] = (byte)(w[(i - 4) * 4 + 0] ^ t0);
                w[i * 4 + 1] = (byte)(w[(i - 4) * 4 + 1] ^ t1);
                w[i * 4 + 2] = (byte)(w[(i - 4) * 4 + 2] ^ t2);
                w[i * 4 + 3] = (byte)(w[(i - 4) * 4 + 3] ^ t3);
            }
            for (int i = 0; i < 44; i++)
                _rk[i] = ((uint)w[i * 4] << 24) | ((uint)w[i * 4 + 1] << 16) | ((uint)w[i * 4 + 2] << 8) | w[i * 4 + 3];
        }

        private static byte Xt(byte a)
        {
            int r = a << 1;
            return (byte)(((r & 0x100) != 0) ? (r ^ 0x1B) : r);
        }

        private static byte Mul(byte a, byte b)
        {
            byte r = 0;
            for (int i = 0; i < 8; i++)
            {
                if ((b & 1) != 0) r ^= a;
                a = Xt(a);
                b >>= 1;
            }
            return r;
        }

        /// <summary>加密一个 16 字节分组；输出写入 outBuf[outOff..]。语义 == codol_crypto._encrypt_block。</summary>
        public void EncryptBlock(byte[] input, int inOff, byte[] outBuf, int outOff)
        {
            // 状态矩阵 s[r][c]，与 Python 版一致（blk[r + 4*c]）
            byte[,] s = new byte[4, 4];
            for (int c = 0; c < 4; c++)
                for (int r = 0; r < 4; r++)
                    s[r, c] = input[inOff + r + 4 * c];

            AddRoundKey(s, 0);
            for (int rnd = 1; rnd < 10; rnd++)
            {
                for (int r = 0; r < 4; r++)
                    for (int c = 0; c < 4; c++)
                        s[r, c] = SBox[s[r, c]];
                for (int r = 1; r < 4; r++)
                {
                    byte[] row = new byte[4];
                    for (int c = 0; c < 4; c++) row[c] = s[r, (c + r) % 4];
                    for (int c = 0; c < 4; c++) s[r, c] = row[c];
                }
                for (int c = 0; c < 4; c++)
                {
                    byte a0 = s[0, c], a1 = s[1, c], a2 = s[2, c], a3 = s[3, c];
                    s[0, c] = (byte)(Mul(a0, 2) ^ Mul(a1, 3) ^ a2 ^ a3);
                    s[1, c] = (byte)(a0 ^ Mul(a1, 2) ^ Mul(a2, 3) ^ a3);
                    s[2, c] = (byte)(a0 ^ a1 ^ Mul(a2, 2) ^ Mul(a3, 3));
                    s[3, c] = (byte)(Mul(a0, 3) ^ a1 ^ a2 ^ Mul(a3, 2));
                }
                AddRoundKey(s, rnd);
            }
            for (int r = 0; r < 4; r++)
                for (int c = 0; c < 4; c++)
                    s[r, c] = SBox[s[r, c]];
            for (int r = 1; r < 4; r++)
            {
                byte[] row = new byte[4];
                for (int c = 0; c < 4; c++) row[c] = s[r, (c + r) % 4];
                for (int c = 0; c < 4; c++) s[r, c] = row[c];
            }
            AddRoundKey(s, 10);

            for (int c = 0; c < 4; c++)
                for (int r = 0; r < 4; r++)
                    outBuf[outOff + r + 4 * c] = s[r, c];
        }

        private void AddRoundKey(byte[,] s, int round)
        {
            for (int c = 0; c < 4; c++)
            {
                uint w = _rk[round * 4 + c];
                s[0, c] = (byte)(s[0, c] ^ (byte)(w >> 24));
                s[1, c] = (byte)(s[1, c] ^ (byte)(w >> 16));
                s[2, c] = (byte)(s[2, c] ^ (byte)(w >> 8));
                s[3, c] = (byte)(s[3, c] ^ (byte)w);
            }
        }

        /// <summary>原地 XOR 一块数据；等价 battle_server._keystream_xor(key16, seed6, data)。</summary>
        public static byte[] KeystreamXor(byte[] key16, byte[] seed6, byte[] data)
        {
            Aes128 aes = new Aes128(key16);
            byte[] counter = Sha1.Hash(seed6);            // 20 字节计数器
            byte[] outBuf = new byte[data.Length];
            byte[] block = new byte[16];
            for (int off = 0; off < data.Length; off += 16)
            {
                aes.EncryptBlock(counter, 0, block, 0);
                int n = Math.Min(16, data.Length - off);
                for (int j = 0; j < n; j++)
                    outBuf[off + j] = (byte)(data[off + j] ^ block[j]);
                // counter++ (大端回绕到最低字节, 与 Python 版 for j in range(16) 相同)
                for (int j = 0; j < 16; j++)
                {
                    counter[j] = (byte)(counter[j] + 1);
                    if (counter[j] != 0) break;
                }
            }
            return outBuf;
        }

        /// <summary>CBC 加密（不做填充），仅用于阶段 0 密钥交换的诊断/KAT 复核。</summary>
        public static byte[] CbcEncrypt(byte[] key16, byte[] iv16, byte[] data)
        {
            Aes128 aes = new Aes128(key16);
            byte[] outBuf = new byte[data.Length];
            byte[] prev = (byte[])iv16.Clone();
            byte[] blk = new byte[16];
            for (int off = 0; off < data.Length; off += 16)
            {
                for (int j = 0; j < 16; j++) blk[j] = (byte)(data[off + j] ^ prev[j]);
                aes.EncryptBlock(blk, 0, outBuf, off);
                Buffer.BlockCopy(outBuf, off, prev, 0, 16);
            }
            return outBuf;
        }
    }
}
