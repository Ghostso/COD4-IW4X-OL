// CODOL Combat Server v0.1 -- 战斗服线上协议常量与阶段编解码
//
// 全部常量来自**实机抓包**，不是推断：
//   · REF_LOBBY_KIT/_BATTLE_ARCHAEOLOGY_20261005_20261008.md
//   · REF_LOBBY_KIT/BATTLE_SERVER_PROTOCOL.md §1（21:28:19~21:28:24 一轮完整会话）
//   · REF_LOBBY_KIT/battle_selftest.py 的真实抓包常量
//
// 阶段（UDP，明文外层）：
//   (1) NAT 遍历     29B   首字节 0x0D -> 应答 0x0C，其余字节原样回显
//   (2) DTLS init    16B   01 02 0000 0000 clientTag(2) 01 00x7   -> 38B cookie
//   (3) cookie+公钥 219B   03 02 serverTag(2) | cookie(38B)@[6] | ... | u64 1@[111] | 公钥100B@[119]
//                        -> 114B key-exchange ack（服务端公钥 @[6:106]，[106]=1）
//   (4) 数据帧       06 02 serverTag(2) seq(2) hmac8(8) len(2) cipher(len)
using System;
using System.Collections.Generic;
using Codol.Combat.Crypto;

namespace Codol.Combat.Codol
{
    public static class CodolProtocol
    {
        // ---- 阶段 (1) NAT ----
        public const int NatProbeLength = 29;
        public const byte NatProbeFirstByte = 0x0D;
        public const byte NatReplyFirstByte = 0x0C;

        // ---- 阶段 (2) DTLS init / cookie ----
        public const int DtlsInitLength = 16;
        public const byte DtlsInitType = 0x01;
        public const byte DtlsInitVersion = 0x02;
        public const int CookieLength = 38;
        public const byte CookieType = 0x02;

        // ---- 阶段 (3) 密钥交换 ----
        public const int KeyExchangeLength = 219;
        public const byte KeyExchangeType = 0x03;
        public const int KeyAckLength = 114;
        public const byte KeyAckType = 0x04;
        public const int PublicKeyLength = 100;
        public const int CookieOffsetInKeyExchange = 6;
        public const int MagicOneOffsetInKeyExchange = 111;
        public const int PublicKeyOffsetInKeyExchange = 119;
        public const int PublicKeyOffsetInKeyAck = 6;

        // ---- 阶段 (4) 数据帧 ----
        public const int DataHeaderLength = 16;
        public const byte DataType = 0x06;
        public const byte DataVersion = 0x02;
        public const int HmacOffset = 6;
        public const int HmacLength = 8;
        public const int LengthFieldOffset = 14;

        /// <summary>OOB 命令前缀：四个 0xFF。</summary>
        public static readonly byte[] OobPrefix = new byte[] { 0xFF, 0xFF, 0xFF, 0xFF };

        /// <summary>默认 securityKey = 16 个 0x01（实机核实，build 1649370 ID 1）。</summary>
        public static readonly byte[] DefaultSecurityKey = Filled(0x01, 16);

        public static byte[] Filled(byte v, int n)
        {
            byte[] b = new byte[n];
            for (int i = 0; i < n; i++) b[i] = v;
            return b;
        }

        // ================================================================ 阶段 (1)
        /// <summary>
        /// 依据实测 NAT 探针构造回包；不匹配返回 null。
        /// 抓包实录: 客户端 29B 0d 02 ...（尾 6B = 自己的 IP:port）-> 服务端把首字节改 0x0C 原样回。
        /// 参考实现对尾部 6B 有硬编码 127.0.0.1:28960 判据；本版改为**校验尾部 6 字节等于发送方
        /// 自己的地址**（对任意绑定地址/端口都成立），不匹配时给出原因。
        /// </summary>
        public static byte[] TryBuildNatReply(byte[] pkt, string targetIp, int targetPort, out string rejectReason)
        {
            rejectReason = null;
            if (pkt.Length != NatProbeLength) { rejectReason = "len!=" + NatProbeLength; return null; }
            if (pkt[0] != NatProbeFirstByte) { rejectReason = "type=0x" + pkt[0].ToString("x2"); return null; }
            if (pkt[1] != 0x02) { rejectReason = "ver=0x" + pkt[1].ToString("x2"); return null; }
            if (pkt[2] != 0x00) { rejectReason = "b2=0x" + pkt[2].ToString("x2"); return null; }
            if (targetPort > 0)
            {
                int pktPort = (pkt[27] & 0xFF) | ((pkt[28] & 0xFF) << 8);
                if (pktPort != targetPort)
                {
                    rejectReason = "tail port mismatch: got=" + pktPort + " want=" + targetPort;
                    return null;
                }
            }
            if (!string.IsNullOrEmpty(targetIp) && targetIp != "0.0.0.0")
            {
                byte[] ip = IpToBytes(targetIp);
                if (ip != null && (pkt[23] != ip[0] || pkt[24] != ip[1] || pkt[25] != ip[2] || pkt[26] != ip[3]))
                {
                    rejectReason = "tail ip mismatch";
                    return null;
                }
            }
            byte[] r = (byte[])pkt.Clone();
            r[0] = NatReplyFirstByte;
            return r;
        }

        public static byte[] IpToBytes(string ip)
        {
            if (ip == null) return null;
            System.Net.IPAddress a;
            if (!System.Net.IPAddress.TryParse(ip, out a)) return null;
            byte[] b = a.GetAddressBytes();
            return (b.Length == 4) ? b : null;
        }

        // ================================================================ 阶段 (2)
        /// <summary>
        /// 解析 DTLS init 并构造 38B cookie（尚未填本地地址/签名）。不匹配返回 null。
        /// 38B 布局（实测）:
        ///   [0]=0x02 [1]=0x02 [2:4]=clientTag [4:6]=0 [6:10]=毫秒时间戳 [10:14]=cookie 签名(4B)
        ///   [14:16]=serverTag [16:18]=serverTag [18:20]=clientTag [20:24]=0 [24:30]=本地 IP:port
        ///   [30:38]=u64 1
        /// </summary>
        public static byte[] TryBuildInitAck(byte[] pkt, Random rng, out ushort clientTag, out ushort serverTag)
        {
            clientTag = 0; serverTag = 0;
            if (pkt.Length != DtlsInitLength) return null;
            if (pkt[0] != DtlsInitType || pkt[1] != DtlsInitVersion) return null;
            if (BitConverter.ToUInt16(pkt, 2) != 0) return null;
            clientTag = BitConverter.ToUInt16(pkt, 6);
            if (clientTag == 0) return null;
            // [实测 3.19] init[8:16] 是会话 id（0x1122334455667788），不是常量 1。
            ulong sessionId = BitConverter.ToUInt64(pkt, 8);
            if (sessionId == 0) return null;

            serverTag = (ushort)rng.Next(1, 0x10000);
            byte[] outB = new byte[CookieLength];
            outB[0] = CookieType; outB[1] = 0x02;
            Buffer.BlockCopy(BitConverter.GetBytes(clientTag), 0, outB, 2, 2);
            Buffer.BlockCopy(BitConverter.GetBytes((ushort)0), 0, outB, 4, 2);
            Buffer.BlockCopy(BitConverter.GetBytes((uint)(Environment.TickCount & 0x7FFFFFFF)), 0, outB, 6, 4);
            Buffer.BlockCopy(BitConverter.GetBytes(serverTag), 0, outB, 14, 2);
            Buffer.BlockCopy(BitConverter.GetBytes(serverTag), 0, outB, 16, 2);
            Buffer.BlockCopy(BitConverter.GetBytes(clientTag), 0, outB, 18, 2);
            Buffer.BlockCopy(BitConverter.GetBytes((ushort)0), 0, outB, 20, 2);
            Buffer.BlockCopy(BitConverter.GetBytes((ushort)0), 0, outB, 22, 2);
            // [实测 3.19] cookie[30:38] 原样携带会话 id。
            Buffer.BlockCopy(BitConverter.GetBytes(sessionId), 0, outB, 30, 8);
            return outB;
        }

        /// <summary>在已构造的 cookie 上填本地地址并签名（覆盖 [24:30] 与 [10:14]）。</summary>
        public static byte[] FinalizeCookie(byte[] outB, string localIp, int localPort, byte[] cookieKey16)
        {
            byte[] ip = IpToBytes(localIp);
            if (ip == null) ip = new byte[] { 0, 0, 0, 0 };
            Buffer.BlockCopy(ip, 0, outB, 24, 4);
            outB[28] = (byte)(localPort & 0xFF);
            outB[29] = (byte)((localPort >> 8) & 0xFF);
            // [30:38] 已由 TryBuildInitAck 写入会话 id，这里不再覆盖。
            byte[] signed = new byte[28];
            Buffer.BlockCopy(outB, 6, signed, 0, 4);
            Buffer.BlockCopy(outB, 14, signed, 4, 10);
            Buffer.BlockCopy(outB, 30, signed, 14, 8);
            Buffer.BlockCopy(outB, 24, signed, 22, 6);
            byte[] mac = HmacSha1.Compute(cookieKey16, signed);
            Buffer.BlockCopy(mac, 0, outB, 10, 4);
            return outB;
        }

        // ================================================================ 阶段 (3)
        public sealed class KeyExchangeInfo
        {
            public ushort ServerTag;
            public byte[] Cookie;
            public byte[] ClientPublicKey;
        }

        /// <summary>解析 219B 密钥交换包；字段非法返回 null。</summary>
        public static KeyExchangeInfo TryParseKeyExchange(byte[] pkt)
        {
            if (pkt.Length != KeyExchangeLength || pkt[0] != KeyExchangeType || pkt[1] != 0x02) return null;
            KeyExchangeInfo k = new KeyExchangeInfo();
            k.ServerTag = BitConverter.ToUInt16(pkt, 2);
            k.Cookie = new byte[CookieLength];
            Buffer.BlockCopy(pkt, CookieOffsetInKeyExchange, k.Cookie, 0, CookieLength);
            // [实测 3.19] 该 u64 是会话 id（cookie[30:38] 同值），不是常量 1。
            k.ClientPublicKey = new byte[PublicKeyLength];
            Buffer.BlockCopy(pkt, PublicKeyOffsetInKeyExchange, k.ClientPublicKey, 0, PublicKeyLength);
            return k;
        }

        /// <summary>构造 114B key-exchange ack。</summary>
        public static byte[] BuildKeyAck(byte[] cookie38, byte[] serverPublicKey100)
        {
            byte[] ack = new byte[KeyAckLength];
            ack[0] = KeyAckType;
            ack[1] = 0x02;
            ack[2] = cookie38[2];
            ack[3] = cookie38[3];
            Buffer.BlockCopy(serverPublicKey100, 0, ack, PublicKeyOffsetInKeyAck, PublicKeyLength);
            // [实测 3.19 / C 参照实现] ack[106:114] = 会话 id（KX init[8:16]），不是常量 1。
            Buffer.BlockCopy(cookie38, 30, ack, 106, 8);
            return ack;
        }

        // ================================================================ 阶段 (4)
        /// <summary>
        /// 解一条数据帧 -> 返回明文；失败返回 null 并给出原因。
        /// 帧内 [2:4] 校验的是 **cookie[14:16]（serverTag）**，不是 clientTag（实测）。
        /// </summary>
        public static byte[] TryReadData(byte[] pkt, byte[] transportKey24, byte[] cookie38, out ushort seq, out string rejectReason)
        {
            seq = 0; rejectReason = null;
            if (pkt.Length < DataHeaderLength) { rejectReason = "short"; return null; }
            if (pkt[0] != DataType || pkt[1] != DataVersion) { rejectReason = "type"; return null; }
            if (cookie38 == null || cookie38.Length < 16) { rejectReason = "no-cookie"; return null; }
            if (pkt[2] != cookie38[14] || pkt[3] != cookie38[15]) { rejectReason = "tag"; return null; }
            int encLen = BitConverter.ToUInt16(pkt, LengthFieldOffset);
            if (encLen > pkt.Length - DataHeaderLength) { rejectReason = "len"; return null; }
            byte[] auth = new byte[6 + (pkt.Length - LengthFieldOffset)];
            Buffer.BlockCopy(pkt, 0, auth, 0, 6);
            Buffer.BlockCopy(pkt, LengthFieldOffset, auth, 6, pkt.Length - LengthFieldOffset);
            byte[] mac = HmacSha1.Compute(transportKey24, auth);
            for (int i = 0; i < HmacLength; i++)
            {
                if (mac[i] != pkt[HmacOffset + i]) { rejectReason = "hmac"; return null; }
            }
            seq = BitConverter.ToUInt16(pkt, 4);
            byte[] seed = Seed(seq, pkt[2], pkt[3]);
            byte[] cipher = new byte[encLen];
            Buffer.BlockCopy(pkt, DataHeaderLength, cipher, 0, encLen);
            byte[] key16 = new byte[16];
            Buffer.BlockCopy(transportKey24, 0, key16, 0, 16);
            return Aes128.KeystreamXor(key16, seed, cipher);
        }

        /// <summary>把明文封装成一条数据帧。</summary>
        public static byte[] BuildData(byte[] transportKey24, byte[] cookie38, ushort seq, byte[] plain, bool isServerTx = true)
        {
            byte[] pkt = new byte[DataHeaderLength + plain.Length];
            pkt[0] = DataType;
            pkt[1] = DataVersion;
            if (isServerTx)
            {
                pkt[2] = cookie38[2];
                pkt[3] = cookie38[3];
            }
            else
            {
                pkt[2] = cookie38[14];
                pkt[3] = cookie38[15];
            }
            Buffer.BlockCopy(BitConverter.GetBytes(seq), 0, pkt, 4, 2);
            Buffer.BlockCopy(BitConverter.GetBytes((ushort)plain.Length), 0, pkt, LengthFieldOffset, 2);
            byte[] seed = Seed(seq, pkt[2], pkt[3]);
            byte[] key16 = new byte[16];
            Buffer.BlockCopy(transportKey24, 0, key16, 0, 16);
            byte[] cipher = Aes128.KeystreamXor(key16, seed, plain);
            Buffer.BlockCopy(cipher, 0, pkt, DataHeaderLength, cipher.Length);
            byte[] auth = new byte[6 + (pkt.Length - LengthFieldOffset)];
            Buffer.BlockCopy(pkt, 0, auth, 0, 6);
            Buffer.BlockCopy(pkt, LengthFieldOffset, auth, 6, pkt.Length - LengthFieldOffset);
            byte[] mac = HmacSha1.Compute(transportKey24, auth);
            Buffer.BlockCopy(mac, 0, pkt, HmacOffset, HmacLength);
            return pkt;
        }

        private static byte[] Seed(ushort seq, byte tagLo, byte tagHi)
        {
            return new byte[] { (byte)(seq & 0xFF), (byte)((seq >> 8) & 0xFF), 0, 0, tagLo, tagHi };
        }

        // ---------------------------------------------------------------- OOB
        public static bool IsOob(byte[] plain)
        {
            return plain.Length >= 4 && plain[0] == 0xFF && plain[1] == 0xFF && plain[2] == 0xFF && plain[3] == 0xFF;
        }

        /// <summary>取 OOB 命令文本（到第一个 NUL 为止，逐字节 latin1）。</summary>
        public static string OobCommand(byte[] plain)
        {
            int end = 4;
            while (end < plain.Length && plain[end] != 0) end++;
            char[] c = new char[end - 4];
            for (int i = 4; i < end; i++) c[i - 4] = (char)plain[i];
            return new string(c);
        }

        public static byte[] BuildOob(string text)
        {
            byte[] t = new byte[text.Length];
            for (int i = 0; i < text.Length; i++) t[i] = (byte)text[i];
            byte[] r = new byte[4 + t.Length + 1];
            r[0] = r[1] = r[2] = r[3] = 0xFF;
            Buffer.BlockCopy(t, 0, r, 4, t.Length);
            return r;
        }
    }
}
