// CODOL Combat Server v0.1 -- 权威会话描述符导出
//
// 解决的问题（一个**静默失败**模式）：
//   战斗服必须让大厅把"去哪台战斗服"的地址指向**本机实际监听**的地址，并且
//   必须与大厅使用**同一个 16B securityKey**。这两者不一致时，客户端会
//   连到一个不存在的地址，或者连上了但 ECDH 派生的传输密钥与本服不同 ——
//   表现为"没有任何错误、就是收不到包"。这类故障靠日志几乎无法定位。
//
// 因此本模块把本服的权威描述符**落盘**，让大厅/校验脚本可以直接消费同一份字节，
//   而不是各自硬编码 IP、端口与密钥。
//   导出物（OutDir，默认 config/session_descriptor）：
//     session_record.bin          matchmaking session 记录（长度随地图名变化）
//     session_record_258.bin      仅当记录正好 258B 时的旧版兼容别名
//     mission_normal.bin          21/5 普通 mission session 对象
//     mission_firingrange.bin     21/5 靶场 mission session 对象
//     battle_security_key.txt     16B securityKey（hex，大写）
//     endpoint.txt                ip:port
//     session_descriptor.json     以上各项的元数据 + SHA-256
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Security.Cryptography;
using System.Text;
using Codol.Combat.Net;

namespace Codol.Combat.Engine
{
    public sealed class SessionExport
    {
        public string OutDir;
        public byte[] SessionRecord;
        public byte[] MissionNormal;
        public byte[] MissionFiringRange;
        public byte[] SecurityKey;
        public string Endpoint;
        public string Written;

        public readonly List<string> Files = new List<string>();
    }

    public static class SessionExporter
    {
        public const string DefaultOutDir = "session_descriptor";

        /// <summary>构造导出内容（不落盘）。</summary>
        public static SessionExport Build(ServerConfig cfg)
        {
            string ip; int port;
            cfg.SessionEndpointParts(out ip, out port);
            byte[] ipBytes = global::Codol.Combat.Codol.CodolProtocol.IpToBytes(ip);
            if (ipBytes == null || port < 1 || port > 65535)
                throw new ArgumentException("会话端点必须是有效的 IPv4:port");
            byte[] sk = cfg.SecurityKey();

            SessionExport e = new SessionExport();
            e.OutDir = cfg.SessionExportDir;
            e.SecurityKey = sk;
            e.Endpoint = ip + ":" + port.ToString(CultureInfo.InvariantCulture);
            e.SessionRecord = global::Codol.Combat.Codol.SessionDescriptor.BuildSessionRecord(
                global::Codol.Combat.Codol.SessionDescriptor.DefaultSessionId, ipBytes, port,
                cfg.SessionGameType, cfg.SessionMaxPlayers, cfg.SessionCurrentPlayers,
                cfg.SessionMapName, sk, global::Codol.Combat.Codol.SessionDescriptor.RoomHostUid);
            e.MissionNormal = global::Codol.Combat.Codol.SessionDescriptor.BuildMissionSessionObjectForEndpoint(
                false, global::Codol.Combat.Codol.SessionAddrLayout.Extended67, cfg.SessionPlaylist, cfg.SessionMapName, null, null, ipBytes, port);
            e.MissionFiringRange = global::Codol.Combat.Codol.SessionDescriptor.BuildMissionSessionObjectForEndpoint(
                true, global::Codol.Combat.Codol.SessionAddrLayout.Extended67, 1, "mp_firingrange", null, null, ipBytes, port);
            return e;
        }

        /// <summary>把描述符写到 cfg.SessionExportDir。返回导出对象（含实际写入的文件名）。</summary>
        public static SessionExport Export(ServerConfig cfg, Logger log)
        {
            SessionExport e = Build(cfg);
            string dir = e.OutDir;
            if (string.IsNullOrEmpty(dir)) dir = DefaultOutDir;
            if (!Path.IsPathRooted(dir))
            {
                string cand = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, dir);
                dir = Directory.Exists(cand) || !File.Exists(cand) ? cand : Path.GetFullPath(dir);
            }
            Directory.CreateDirectory(dir);

            WriteFile(dir, "session_record.bin", e.SessionRecord, e.Files);
            string legacyRecord = Path.Combine(dir, "session_record_258.bin");
            if (e.SessionRecord.Length == 258)
                WriteFile(dir, "session_record_258.bin", e.SessionRecord, e.Files);
            else if (File.Exists(legacyRecord))
                File.Delete(legacyRecord);
            WriteFile(dir, "mission_normal.bin", e.MissionNormal, e.Files);
            WriteFile(dir, "mission_firingrange.bin", e.MissionFiringRange, e.Files);
            WriteText(dir, "battle_security_key.txt", ToHex(e.SecurityKey), e.Files);
            WriteText(dir, "endpoint.txt", e.Endpoint, e.Files);

            StringBuilder j = new StringBuilder();
            j.AppendLine("{");
            j.AppendLine("  \"server\": \"CODOL Combat Server v" + Program.Version + "\",");
            j.AppendLine("  \"endpoint\": \"" + e.Endpoint + "\",");
            j.AppendLine("  \"security_key_hex\": \"" + ToHex(e.SecurityKey) + "\",");
            j.AppendLine("  \"session_addr_layout\": \"" + cfg.SessionAddrLayout + "\",");
            j.AppendLine("  \"session_map\": \"" + cfg.SessionMapName + "\",");
            j.AppendLine("  \"session_game_type\": " + cfg.SessionGameType.ToString(CultureInfo.InvariantCulture) + ",");
            j.AppendLine("  \"session_max_players\": " + cfg.SessionMaxPlayers.ToString(CultureInfo.InvariantCulture) + ",");
            j.AppendLine("  \"session_current_players\": " + cfg.SessionCurrentPlayers.ToString(CultureInfo.InvariantCulture) + ",");
            j.AppendLine("  \"session_record_file\": \"session_record.bin\",");
            j.AppendLine("  \"session_record_bytes\": " + e.SessionRecord.Length + ",");
            j.AppendLine("  \"session_record_sha256\": \"" + Sha256(e.SessionRecord) + "\",");
            j.AppendLine("  \"mission_normal_bytes\": " + e.MissionNormal.Length + ",");
            j.AppendLine("  \"mission_normal_sha256\": \"" + Sha256(e.MissionNormal) + "\",");
            j.AppendLine("  \"mission_firingrange_bytes\": " + e.MissionFiringRange.Length + ",");
            j.AppendLine("  \"mission_firingrange_sha256\": \"" + Sha256(e.MissionFiringRange) + "\"");
            j.AppendLine("}");
            WriteText(dir, "session_descriptor.json", j.ToString(), e.Files);

            e.Written = dir;
            if (log != null)
                log.Info("SESSION", "权威会话描述符已导出 -> " + dir + " (" + e.Files.Count + " 个文件, 端点 " +
                                    e.Endpoint + ", record=" + e.SessionRecord.Length + "B)");
            return e;
        }

        private static string ToHex(byte[] b)
        {
            StringBuilder s = new StringBuilder(b.Length * 2);
            for (int i = 0; i < b.Length; i++) s.Append(b[i].ToString("X2", CultureInfo.InvariantCulture));
            return s.ToString();
        }

        public static string Sha256(byte[] b)
        {
            using (SHA256 sha = SHA256.Create())
            {
                byte[] h = sha.ComputeHash(b);
                StringBuilder s = new StringBuilder(h.Length * 2);
                for (int i = 0; i < h.Length; i++) s.Append(h[i].ToString("x2", CultureInfo.InvariantCulture));
                return s.ToString();
            }
        }

        private static void WriteFile(string dir, string name, byte[] data, List<string> files)
        {
            string p = Path.Combine(dir, name);
            File.WriteAllBytes(p, data);
            files.Add(p + " (" + data.Length + "B)");
        }

        private static void WriteText(string dir, string name, string text, List<string> files)
        {
            string p = Path.Combine(dir, name);
            File.WriteAllText(p, text);
            files.Add(p + " (" + text.Length + "ch)");
        }
    }
}
