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
        /// <summary>key 的来源（bootstrap / key_file / config / default / file-zero）。</summary>
        public string KeySource;
        /// <summary>key 文件的 mtime（UTC ticks）；0 = 非文件来源。</summary>
        public long KeyGeneration;
        /// <summary>key 实际读取的文件路径（可空）。</summary>
        public string KeyFile;

        public readonly List<string> Files = new List<string>();
    }

    public static class SessionExporter
    {
        public const string DefaultOutDir = "session_descriptor";

        /// <summary>构造导出内容（不落盘）。启动引导：使用配置/默认 key。</summary>
        public static SessionExport Build(ServerConfig cfg)
        {
            return Build(cfg, cfg.SecurityKey(), "bootstrap", 0, null);
        }

        /// <summary>
        /// 用**指定**的 16B key 构造导出内容。
        /// KX 时解析出的本局客户端键必须走这里重导出——否则描述符会一直停留在启动值，
        /// 大厅按描述符下发的 key 与数据帧实际使用的 key 不同 = 连上后静默丢包。
        /// </summary>
        public static SessionExport Build(ServerConfig cfg, byte[] sk, string keySource,
                                          long keyGeneration, string keyFile)
        {
            string ip; int port;
            cfg.SessionEndpointParts(out ip, out port);
            byte[] ipBytes = global::Codol.Combat.Codol.CodolProtocol.IpToBytes(ip);
            if (ipBytes == null || port < 1 || port > 65535)
                throw new ArgumentException("会话端点必须是有效的 IPv4:port");
            if (sk == null || sk.Length != 16)
                throw new ArgumentException("securityKey 必须是 16 字节");
            if (string.IsNullOrEmpty(cfg.SessionMapName))
                throw new ArgumentException("会话地图未解析（session_map=auto 时必须在客户端选图后导出，禁止回退固定图）");

            SessionExport e = new SessionExport();
            e.OutDir = cfg.SessionExportDir;
            e.SecurityKey = sk;
            e.KeySource = keySource;
            e.KeyGeneration = keyGeneration;
            e.KeyFile = keyFile;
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

        /// <summary>把描述符写到 cfg.SessionExportDir（启动引导：配置/默认 key）。</summary>
        public static SessionExport Export(ServerConfig cfg, Logger log)
        {
            return ExportWithKey(cfg, log, cfg.SecurityKey(), "bootstrap", 0, null);
        }

        /// <summary>
        /// 用指定 key 导出。KX 解析到本局客户端键后必须调用本方法，让
        /// 描述符与 ECDH 实际使用的 key 属于同一 generation。
        /// 所有文件都走 temp + File.Replace 原子替换，JSON 最后写（提交标记）。
        /// </summary>
        public static SessionExport ExportWithKey(ServerConfig cfg, Logger log, byte[] sk,
                                                  string keySource, long keyGeneration, string keyFile)
        {
            SessionExport e = Build(cfg, sk, keySource, keyGeneration, keyFile);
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
            j.AppendLine("  \"key_source\": \"" + (e.KeySource ?? "") + "\",");
            j.AppendLine("  \"key_sha256\": \"" + Sha256(e.SecurityKey) + "\",");
            j.AppendLine("  \"key_generation\": " + e.KeyGeneration.ToString(CultureInfo.InvariantCulture) + ",");
            j.AppendLine("  \"key_file\": \"" + (e.KeyFile ?? "").Replace("\\", "\\\\") + "\",");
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
                                    e.Endpoint + ", record=" + e.SessionRecord.Length + "B, key_source=" +
                                    (e.KeySource ?? "") + ", key_sha256=" + Sha256(e.SecurityKey) + ")");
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
            string tmp = p + ".tmp";
            using (FileStream fs = new FileStream(tmp, FileMode.Create, FileAccess.Write, FileShare.None))
            {
                fs.Write(data, 0, data.Length);
                fs.Flush(true);
            }
            Replace(tmp, p);
            files.Add(p + " (" + data.Length + "B)");
        }

        private static void WriteText(string dir, string name, string text, List<string> files)
        {
            string p = Path.Combine(dir, name);
            string tmp = p + ".tmp";
            byte[] data = new UTF8Encoding(false).GetBytes(text);
            using (FileStream fs = new FileStream(tmp, FileMode.Create, FileAccess.Write, FileShare.None))
            {
                fs.Write(data, 0, data.Length);
                fs.Flush(true);
            }
            Replace(tmp, p);
            files.Add(p + " (" + text.Length + "ch)");
        }

        /// <summary>同目录原子替换：先写完临时文件，再 File.Replace/Move。</summary>
        private static void Replace(string tmp, string final)
        {
            if (File.Exists(final))
            {
                try { File.Replace(tmp, final, null); return; }
                catch (PlatformNotSupportedException) { }
                catch (IOException) { }
            }
            if (File.Exists(final)) File.Delete(final);
            File.Move(tmp, final);
        }
    }
}
