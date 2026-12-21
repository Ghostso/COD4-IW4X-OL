// CODOL Combat Server v0.1 -- 离线复放客户端（测试用）
//
// 逐条移植自 REF_LOBBY_KIT/battle_selftest.py::FakeClient。
// 它**不做游戏逻辑**，只按实机抓包的字节顺序复放一个客户端，用于在没有游戏的情况下
// 验证服务端整条链：NAT -> DTLS init -> cookie+公钥 -> 数据帧 -> OOB -> usercmd。
//
// 常量全部来自实机抓包（battle_srv.log 21:28:19~21:28:24）。
using System;
using System.Collections.Generic;
using Codol.Combat.Crypto;

namespace Codol.Combat.Codol
{
    public sealed class CodolClientReplay
    {
        // ---- 真实抓包常量 ----
        public static readonly byte[] NatProbe = HexToBytes(
            "0d0200e50f34bf0c6b7f282c223021df5dc0a85501fb557f0000012071");
        public static readonly byte[] DtlsInit = HexToBytes("010200000000d2410100000000000000");
        public const string OobGetChallenge = "getchallenge 0 \"e7c8a98a6b4c2d0e\"";
        public const string OobConnect =
            "connect e7c8a98a6b4c2d0e \"\\name\\TTctRThTNkNsaWVudA==\\xuid\\e7c8a98a6b4c2d0e\\natType\\1\"";
        /// <summary>实录解出的 14B usercmd 明文（不是全零 —— 全零会触发 REJECT_USERCMD）。</summary>
        public static readonly byte[] RealUserCmd14 = HexToBytes("0100000000000000000000000002");

        public static byte[] HexToBytes(string hex)
        {
            byte[] b = new byte[hex.Length / 2];
            for (int i = 0; i < b.Length; i++)
                b[i] = Convert.ToByte(hex.Substring(i * 2, 2), 16);
            return b;
        }

        public static string BytesToHex(byte[] b)
        {
            System.Text.StringBuilder sb = new System.Text.StringBuilder(b.Length * 2);
            for (int i = 0; i < b.Length; i++) sb.Append(b[i].ToString("x2"));
            return sb.ToString();
        }

        // ---- 状态 ----
        public ushort Seq;
        public byte[] Key;              // 24B 传输密钥
        public byte[] Cookie;           // 38B
        public ushort ServerTag;
        public readonly ushort ClientTag;
        public P224KeyPair ClientKey;
        public readonly List<string> OobSeen = new List<string>();
        public readonly List<byte[]> DataSeen = new List<byte[]>();
        public uint GameStateSeq;
        public byte[] GameStatePlain;

        public CodolClientReplay(Random rng)
        {
            ClientTag = BitConverter.ToUInt16(DtlsInit, 6);
            ClientKey = P224.GenKeyPair(rng);
        }

        // ---------------------------------------------------------------- (1) NAT
        public bool CheckNatReply(byte[] reply, out string error)
        {
            error = null;
            if (reply == null) { error = "NAT 无应答"; return false; }
            if (reply.Length != 29) { error = "NAT 应答长度 " + reply.Length + " != 29"; return false; }
            if (reply[0] != 0x0C || reply[1] != 0x02)
            { error = "NAT 应答首字节 " + reply[0].ToString("x2") + reply[1].ToString("x2") + " != 0c02"; return false; }
            for (int i = 2; i < 29; i++)
            {
                if (reply[i] != NatProbe[i])
                { error = "NAT 应答体与探针不一致 @+" + i; return false; }
            }
            return true;
        }

        // ---------------------------------------------------------------- (2) cookie
        public bool CheckCookie(byte[] reply, out string error)
        {
            error = null;
            if (reply == null) { error = "DTLS init 无应答"; return false; }
            if (reply.Length != 38) { error = "cookie 长度 " + reply.Length + " != 38"; return false; }
            if (reply[0] != 0x02 || reply[1] != 0x02)
            { error = "cookie 首字节 " + reply[0].ToString("x2") + reply[1].ToString("x2"); return false; }
            if (BitConverter.ToUInt16(reply, 2) != ClientTag) { error = "cookie clientTag 不对"; return false; }
            Cookie = (byte[])reply.Clone();
            ServerTag = BitConverter.ToUInt16(reply, 14);
            return true;
        }

        // ---------------------------------------------------------------- (3) 密钥交换
        /// <summary>构造 219B 密钥交换包。</summary>
        public byte[] BuildKeyExchange()
        {
            byte[] blob = new byte[219];
            blob[0] = 0x03;
            blob[1] = 0x02;
            Buffer.BlockCopy(BitConverter.GetBytes(ServerTag), 0, blob, 2, 2);
            Buffer.BlockCopy(Cookie, 0, blob, 6, Cookie.Length);
            Buffer.BlockCopy(BitConverter.GetBytes(1UL), 0, blob, 111, 8);
            Buffer.BlockCopy(P224.ExportPublicKey(ClientKey.Public), 0, blob, 119, 100);
            return blob;
        }

        /// <summary>处理 114B key ack，独立互推出传输密钥（必须等于服务端）。</summary>
        public bool DeriveTransportKey(byte[] ack, byte[] securityKey16, out string error)
        {
            error = null;
            if (ack == null) { error = "key exchange 无应答"; return false; }
            if (ack.Length != 114) { error = "key ack 长度 " + ack.Length + " != 114"; return false; }
            if (ack[0] != 0x04 || ack[1] != 0x02)
            { error = "key ack 首字节 " + ack[0].ToString("x2") + ack[1].ToString("x2"); return false; }
            if (ack[106] != 1) { error = "key ack[106] != 1"; return false; }
            try
            {
                byte[] pub = new byte[100];
                Buffer.BlockCopy(ack, 6, pub, 0, 100);
                P224Point peer = P224.ImportPublicKey(pub);
                Key = P224.DeriveTransportKey(ClientKey.Private, peer, securityKey16);
            }
            catch (Exception e)
            {
                error = "客户端侧 ECDH 失败: " + e.Message;
                return false;
            }
            return true;
        }

        // ---------------------------------------------------------------- (4) 数据帧
        public byte[] BuildDataFrame(byte[] plain)
        {
            ushort seq = Seq;
            Seq = (ushort)((seq + 1) & 0xFFFF);
            byte[] pkt = new byte[16 + plain.Length];
            pkt[0] = 0x06; pkt[1] = 0x02;
            // ★ 实测: [2:4] 回填的是服务端 cookie 的 serverTag（cookie[14:16]），不是 clientTag。
            pkt[2] = Cookie[14];
            pkt[3] = Cookie[15];
            Buffer.BlockCopy(BitConverter.GetBytes(seq), 0, pkt, 4, 2);
            Buffer.BlockCopy(BitConverter.GetBytes((ushort)plain.Length), 0, pkt, 14, 2);
            byte[] seed = new byte[] { (byte)(seq & 0xFF), (byte)((seq >> 8) & 0xFF), 0, 0, pkt[2], pkt[3] };
            byte[] key16 = new byte[16];
            Buffer.BlockCopy(Key, 0, key16, 0, 16);
            byte[] cipher = Aes128.KeystreamXor(key16, seed, plain);
            Buffer.BlockCopy(cipher, 0, pkt, 16, cipher.Length);
            byte[] auth = new byte[6 + (pkt.Length - 14)];
            Buffer.BlockCopy(pkt, 0, auth, 0, 6);
            Buffer.BlockCopy(pkt, 14, auth, 6, pkt.Length - 14);
            byte[] mac = HmacSha1.Compute(Key, auth);
            Buffer.BlockCopy(mac, 0, pkt, 6, 8);
            return pkt;
        }

        /// <summary>解一条服务端数据帧 -> 明文；失败返回 null。</summary>
        public byte[] ReadDataFrame(byte[] pkt)
        {
            if (pkt.Length < 16 || pkt[0] != 0x06 || pkt[1] != 0x02 || Key == null) return null;
            ushort seq = BitConverter.ToUInt16(pkt, 4);
            int encLen = BitConverter.ToUInt16(pkt, 14);
            byte[] auth = new byte[6 + (pkt.Length - 14)];
            Buffer.BlockCopy(pkt, 0, auth, 0, 6);
            Buffer.BlockCopy(pkt, 14, auth, 6, pkt.Length - 14);
            byte[] mac = HmacSha1.Compute(Key, auth);
            for (int i = 0; i < 8; i++) if (mac[i] != pkt[6 + i]) return null;
            byte[] seed = new byte[] { (byte)(seq & 0xFF), (byte)((seq >> 8) & 0xFF), 0, 0, pkt[2], pkt[3] };
            byte[] key16 = new byte[16];
            Buffer.BlockCopy(Key, 0, key16, 0, 16);
            byte[] cipher = new byte[encLen];
            Buffer.BlockCopy(pkt, 16, cipher, 0, encLen);
            return Aes128.KeystreamXor(key16, seed, cipher);
        }

        public byte[] BuildOobFrame(string text)
        {
            return BuildDataFrame(CodolProtocol.BuildOob(text));
        }

        /// <summary>分类一条服务端数据帧：OOB 命令 或 数据帧。</summary>
        public bool Classify(byte[] plain, out string oobCmd)
        {
            oobCmd = null;
            if (CodolProtocol.IsOob(plain))
            {
                oobCmd = CodolProtocol.OobCommand(plain);
                OobSeen.Add(oobCmd);
                return true;
            }
            DataSeen.Add(plain);
            return false;
        }
    }
}
