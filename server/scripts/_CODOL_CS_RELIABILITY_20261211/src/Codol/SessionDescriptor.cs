// CODOL Combat Server v0.1 -- 权威会话描述符（战斗地址下发通道）
//
// 为什么战斗服需要这个模块（是**缺口修复**，不是外围功能）：
//   MATCHMAKING_SERVICE / TAKEOVER 的静态结论是：客户端"去哪台战斗服"的地址**不由**
//   mmbook accepted 下发，而由 **21/5 findSessions 的 session 对象**下发
//   （MVP-PVE-MATCH-ENTRY-009 §8：ENDPOINT_SOURCE = CONFIRMED）。
//   而战斗服必须与大厅用**同一个地址、同一个 16B securityKey** 才可能被客户端连上
//   （securityKey 是 ECDH 派生的一半输入；两侧不一致 = 传输密钥不一致 = 静默丢包）。
//   因此"权威会话描述符"必须成为战斗服自己的、可校验的产物，而不是只写在大厅脚本里。
//
// 本模块**逐字节**移植自两份已冻结的参考实现，并配黄金向量自测：
//   ① REF_LOBBY_KIT/codol_crypto.build_session_record
//        -> 恶性病毒禁止使用 MatchmakingService.cpp:614-629 + :514-558(writeSessionRecordTail)
//        258B 记录；地址字段 = 37B bdCommonAddr
//   ② REF_LOBBY_KIT/codol_crypto.build_mission_session_object
//        -> 三方 C# CodolLocalLobbyServer.cs:420-488 BuildMissionSessionObject
//        靶场 268B（67B 地址块）/ 普通 237B（24B 地址块）；带 tag 字段流
//
// ★ 诚实边界：本模块只保证"字节与参考实现逐字节一致"。
//   它**不**证明 CODOL 客户端接受该结构 —— 那需要真实客户端接入（阶段 E，需运行授权）。
using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

namespace Codol.Combat.Codol
{
    /// <summary>21/5 会话对象的两种地址块布局（决定 findSessions 回复的字节形态）。</summary>
    public enum SessionAddrLayout
    {
        /// <summary>普通会话对象：24B 地址块（内网 + 外网各 127.0.0.1:28960）。</summary>
        Normal24 = 0,
        /// <summary>靶场/实验布局：67B 地址块（10 个 6B 本地槽 + 公网槽 + NAT 字节）。</summary>
        Extended67 = 1
    }

    public static class SessionDescriptor
    {
        // ============================================================ 带 tag 字段流（protobuf 风格）
        /// <summary>
        /// 最小字段写入器：只实现参考实现用到的那几个 tag。
        /// 标签取值直接决定客户端能否解析：tag 7 = int32 / tag 8 = uint32 /
        /// 0x0A = uint64 / 0x10 = 字符串 / 0x13 = blob。
        /// ★ 有符号 int32 必须用 tag 7；混用 tag 8 会被客户端读取器判非法（C# 注释 466-467）。
        /// </summary>
        public sealed class Buf
        {
            private readonly List<byte> _b = new List<byte>();
            public int Length { get { return _b.Count; } }
            public byte[] Data() { return _b.ToArray(); }

            public Buf U32(uint x) { _b.Add(0x08); Add32(x); return this; }
            public Buf I32(int x) { _b.Add(0x07); Add32(unchecked((uint)x)); return this; }
            public Buf U64(ulong x) { _b.Add(0x0A); Add64(x); return this; }

            /// <summary>blob = 0x13 + (0x08 + u32 长度) + 负载。</summary>
            public Buf Blob(byte[] d)
            {
                _b.Add(0x13); _b.Add(0x08); Add32((uint)d.Length); _b.AddRange(d); return this;
            }

            /// <summary>字符串 = 0x10 + ASCII 负载 + NUL。</summary>
            public Buf String(string s)
            {
                _b.Add(0x10);
                _b.AddRange(Encoding.ASCII.GetBytes(s ?? ""));
                _b.Add(0x00);
                return this;
            }

            private void Add32(uint x)
            {
                for (int i = 0; i < 4; i++) _b.Add((byte)((x >> (8 * i)) & 0xFF));
            }
            private void Add64(ulong x)
            {
                for (int i = 0; i < 8; i++) _b.Add((byte)((x >> (8 * i)) & 0xFF));
            }
        }

        // ============================================================ 门槛常量（错了就崩）
        /// <summary>房间 host uid。绝不能等于玩家自己的 CODOID，否则"加入房间"消息会发给自己并丢弃。</summary>
        public const ulong RoomHostUid = 1000001;
        /// <summary>mp_playlists_shipRetail_release.info 的版本号。</summary>
        public const int PlaylistVersion = 796;
        /// <summary>恶性病毒禁止使用 / 三方共用的固定会话 id。</summary>
        public const ulong DefaultSessionId = 0x1122334455667788UL;
        /// <summary>会话对象 field 2 的 8B sessionId 常量（实测）。</summary>
        public static readonly byte[] MissionSessionIdBlob = new byte[] { 1, 0, 0, 0, 0, 0, 0, 0 };
        /// <summary>靶场 GameType（三方 C# 实测）。</summary>
        public const int GameTypeFiringRange = 0x1000007;
        /// <summary>普通/coop GameType（三方 C# 实测）。</summary>
        public const int GameTypeNormal = 0x1000003;

        public static bool IsAsciiDigits(string s)
        {
            if (string.IsNullOrEmpty(s)) return false;
            for (int i = 0; i < s.Length; i++)
                if (s[i] < '0' || s[i] > '9') return false;
            return true;
        }

        /// <summary>
        /// 37B bdCommonAddr —— 逐字节移植 恶性病毒禁止使用 MatchmakingService.cpp:284-310 commonAddress()。
        /// [ipv4 4B 大端][port 2B 小端] | [00 FF 00 FF 00 00]×4 | 同一端点再 6B | [01]
        /// </summary>
        public static byte[] BuildCommonAddress(byte[] ipv4Be, int port)
        {
            if (ipv4Be == null || ipv4Be.Length != 4) throw new ArgumentException("ipv4Be 必须 4 字节");
            List<byte> b = new List<byte>(37);
            byte[] ep = new byte[6];
            Buffer.BlockCopy(ipv4Be, 0, ep, 0, 4);
            ep[4] = (byte)(port & 0xFF);
            ep[5] = (byte)((port >> 8) & 0xFF);
            b.AddRange(ep);
            for (int i = 0; i < 4; i++)
                b.AddRange(new byte[] { 0x00, 0xFF, 0x00, 0xFF, 0x00, 0x00 });
            b.AddRange(ep);
            b.Add(0x01);
            return b.ToArray();
        }

        // ============================================================ ① 258B session 记录
        /// <summary>
        /// 构造 1 条 matchmaking session 对象（完整 258 字节）—— 对应 findSessions(queryKind=1)。
        /// 移植自 REF_LOBBY_KIT/codol_crypto.build_session_record（恶性病毒禁止使用 :614-629 + :514-558）。
        /// 门槛：① 逐字段构造（贴不透明描述符会填成 37 导致下游访问违例）
        ///       ② roomId 必须是非零十进制字符串（否则每次加入都被判"被踢"）
        ///       ③ host uid 不能等于玩家自己的 CODOID
        /// </summary>
        public static byte[] BuildSessionRecord(ulong sessionId, byte[] hostIpv4, int hostPort,
            int gameType, int maxPlayers, int currentPlayers, string mapName,
            byte[] securityKey, ulong roomHostUid)
        {
            long roomId = (long)(sessionId & 0x7FFFFFFFUL) | 1L;   // 强制非零
            Buf ob = new Buf();
            // ---- 5 个前置字段 ----
            ob.Blob(BuildCommonAddress(hostIpv4, hostPort));                       // ① Hostaddress
            ob.Blob(U64Le(sessionId));                                            // ② SessionId
            ob.U32((uint)gameType);                                               // ③ GameType
            ob.U32((uint)maxPlayers);                                             // ④ MaxPlayers
            ob.U32((uint)currentPlayers);                                         // ⑤ CurrentPlayers
            // ---- 记录尾 ----
            ob.String(roomId.ToString(CultureInfo.InvariantCulture));             // 1 roomId
            ob.U64(roomHostUid);                                                  // 2 host uid
            ob.String(mapName);                                                   // 3 地图名
            ob.I32(unchecked((int)0xD692ADAB));                                   // 4 query criterion
            for (int i = 0; i < 6; i++) ob.I32(0);                                // 5
            byte[] sk = new byte[16];
            if (securityKey != null) Buffer.BlockCopy(securityKey, 0, sk, 0, Math.Min(16, securityKey.Length));
            ob.Blob(sk);                                                          // 6 16B securityKey
            ob.I32(19); ob.I32(0); ob.I32(0);                                     // 7/8
            ob.I32(8); ob.I32(-1);                                                // 9/10
            ob.I32(PlaylistVersion); ob.I32(30);                                  // 11/12
            ob.I32(0); ob.I32(7); ob.I32(0);                                      // 13
            ob.I32(0x0C0DE001);                                                   // 14 room id
            ob.U64(roomHostUid);                                                  // 15 demonwareID
            ob.I32(0); ob.I32(0); ob.I32(0); ob.I32(1); ob.I32(0);                // 16
            return ob.Data();
        }

        private static byte[] U64Le(ulong v)
        {
            byte[] r = new byte[8];
            for (int i = 0; i < 8; i++) r[i] = (byte)((v >> (8 * i)) & 0xFF);
            return r;
        }

        // ============================================================ ② 21/5 mission session 对象
        /// <summary>
        /// 构造 21/5 findSessions 的**单个** session 对象。
        /// 移植自 REF_LOBBY_KIT/codol_crypto.build_mission_session_object
        /// （三方 C# CodolLocalLobbyServer.cs:420-488 BuildMissionSessionObject）。
        /// 长度：靶场 / Extended67 = 268B；Normal24 = 237B。
        /// </summary>
        public static byte[] BuildMissionSessionObject(bool firingRange, SessionAddrLayout layout,
            int? playlist, string mapName, int? gameTypeOverride, int? maxPlayersOverride)
        {
            return BuildMissionSessionObjectForEndpoint(firingRange, layout, playlist, mapName,
                gameTypeOverride, maxPlayersOverride, new byte[] { 127, 0, 0, 1 }, 28960);
        }

        /// <summary>Build a mission object for the actual advertised battle endpoint.</summary>
        public static byte[] BuildMissionSessionObjectForEndpoint(bool firingRange, SessionAddrLayout layout,
            int? playlist, string mapName, int? gameTypeOverride, int? maxPlayersOverride,
            byte[] hostIpv4, int hostPort)
        {
            if (hostIpv4 == null || hostIpv4.Length != 4) throw new ArgumentException("hostIpv4 必须是 4 字节 IPv4");
            if (hostPort < 1 || hostPort > 65535) throw new ArgumentOutOfRangeException("hostPort");
            // [RE wave3] 客户端只接受 67B 地址块（0xB95C50 要求 0x43）；24B 分支不再产生。
            bool extend = true;
            byte[] mapBytes = Encoding.ASCII.GetBytes(mapName ?? "");
            string map;
            // 24B 表头 = 4B 前导 + 6B 端点 + 8B 间隔 + 6B 端点
            int header = extend ? 67 : 24;
            byte[] addr = new byte[header];

            if (extend)
            {
                // 0xB95C50 要求地址块长度 0x43(=67)；0xB750B0 读 10 个 6B 本地槽 + 1 个公网槽 + NAT 字节
                Buffer.BlockCopy(hostIpv4, 0, addr, 0, 4);
                addr[4] = (byte)(hostPort & 0xFF); addr[5] = (byte)(hostPort >> 8);
                Buffer.BlockCopy(hostIpv4, 0, addr, 60, 4);
                addr[64] = (byte)(hostPort & 0xFF); addr[65] = (byte)(hostPort >> 8);
                addr[66] = 1;                               // 实验性本地 NAT 分类
            }
            else
            {
                // 两个端点槽均写入调用方声明的 IPv4:port。
                Buffer.BlockCopy(hostIpv4, 0, addr, 0, 4);
                addr[4] = (byte)(hostPort & 0xFF); addr[5] = (byte)(hostPort >> 8);
                Buffer.BlockCopy(hostIpv4, 0, addr, 18, 4);
                addr[22] = (byte)(hostPort & 0xFF); addr[23] = (byte)(hostPort >> 8);
            }

            map = mapBytes.Length == 0 ? null : Encoding.ASCII.GetString(mapBytes);
            if (map == null) map = firingRange ? "mp_firingrange" : "coop_training_mp_cargoship";
            int gameType = gameTypeOverride.HasValue
                ? gameTypeOverride.Value
                : (firingRange ? GameTypeFiringRange : GameTypeNormal);
            int maxPlayers = maxPlayersOverride.HasValue
                ? maxPlayersOverride.Value
                : (firingRange ? 1 : 4);

            Buf ob = new Buf();
            ob.Blob(addr);                                              // 1 地址 blob
            ob.Blob(MissionSessionIdBlob);                              // 2 SessionId
            ob.U32(0); ob.U32(0); ob.U32(1);                            // 3-5 Players = 1
            ob.String(map);                                             // 6 map
            ob.U64(1);                                                  // 7
            ob.String("localhost");                                     // 8 hostname
            ob.I32(gameType);                                           // 9 GameType
            ob.I32(playlist.HasValue ? playlist.Value : 1);              // 10 Playlist
            ob.I32(0);                                                  // 11
            ob.U32(0xFFFFFFFF);                                         // 12 LicenseType
            ob.I32(0); ob.I32(0); ob.I32(0);                            // 13-15
            ob.Blob(new byte[0]);                                       // 16 空 blob
            ob.I32(maxPlayers);                                         // 17 MaxPlayers
            for (int i = 0; i < 10; i++) ob.I32(0);                     // 18-27
            ob.U64(1);                                                  // 28
            for (int i = 0; i < 5; i++) ob.I32(0);                      // 29-33
            return ob.Data();
        }
    }
}
