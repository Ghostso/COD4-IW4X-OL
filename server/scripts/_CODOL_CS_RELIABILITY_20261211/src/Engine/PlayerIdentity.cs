// CODOL Combat Server v0.1 -- 玩家身份与重连状态策略
//
// ============================ 证据边界（先读这段） ============================
// 1) 字段存在 = CONFIRMED（仅 3.19）：OOB `connect` 命令在实机抓包里携带
//    `\name\` 与 `\xuid\`：
//       connect <challengeToken> "\name\TTctRThTNkNsaWVudA==\xuid\e7c8a98a6b4c2d0e\natType\1"
//    来源：REF_LOBBY_KIT/battle_srv.log 抓包常量（CodolClientReplay.OobConnect 逐字复刻）；
//          审计 CODOL-BATTLE-SERVER-REVERSE-COVERAGE-001 §02 步骤 5 记为 CONFIRMED。
// 2) 可靠性判定（关键）：本服**没有**任何服务端校验依据 —— 没有票据、没有签名、
//    没有权威账号后端。因此 `\xuid\` 只能是**客户端自述**，不能视为已验证身份。
//    审计 §02 步骤 8 同时把"断线/重连语义"记为 **UNKNOWN（BQ-09）**。
//
// ============================ 由此推出的纪律 ============================
// · 身份键**只**取 `\xuid\`；**绝不**用 ip:port（禁止"仅凭地址相同即同一玩家"）。
// · 默认策略 = ReconnectMode.Off（不恢复）。仅当运维显式配置
//   `reconnect_policy = identity` 时才启用恢复 —— 那是运维对"自述身份可接受"的显式决定。
// · PlayerRestoreRecord **按构造**不持有任何传输/会话/密钥/序列/计时字段，
//   "旧传输密钥跨会话残留"在类型层面就不可表达。
using System;
using System.Collections.Generic;

namespace Codol.Combat.Engine
{
    /// <summary>重连状态策略。Off = 从不恢复（默认）；Identity = 仅按 `\xuid\` 恢复。</summary>
    public enum ReconnectMode
    {
        Off = 0,
        Identity = 1
    }

    public enum IdentityKind
    {
        None = 0,
        Xuid = 1
    }

    /// <summary>
    /// 玩家身份。Verified 恒为 false —— 本服没有服务端校验依据，
    /// 这个字段存在的意义是**强制调用点显式面对"这是自述身份"**，而不是被误当成可信。
    /// </summary>
    public sealed class PlayerIdentity
    {
        public readonly IdentityKind Kind;
        public readonly string Xuid;    // 已规范化（去空白 + 小写）；None 时为 null
        public readonly string Name;    // `\name\` 原样；仅用于日志/诊断，**不作为身份键**
        public readonly bool Verified;  // 恒 false

        private PlayerIdentity(IdentityKind kind, string xuid, string name)
        {
            Kind = kind; Xuid = xuid; Name = name; Verified = false;
        }

        public static readonly PlayerIdentity None = new PlayerIdentity(IdentityKind.None, null, null);

        /// <summary>可用于恢复缓存的身份键；None/空 -> null（调用方据此拒绝恢复）。</summary>
        public string Key { get { return (Kind == IdentityKind.Xuid) ? Xuid : null; } }

        public bool HasKey { get { return !string.IsNullOrEmpty(Key); } }

        /// <summary>日志用的短键（避免整串 xuid 进日志）。</summary>
        public string ShortKey
        {
            get
            {
                string k = Key;
                if (string.IsNullOrEmpty(k)) return "(none)";
                return (k.Length <= 8) ? k : (k.Substring(0, 8) + "...");
            }
        }

        /// <summary>
        /// 从 OOB `connect` 命令解析身份。
        /// 形状: connect &lt;token&gt; "\k\v\k\v..." —— 取 `\xuid\` 作为身份键，
        /// `\name\` 只作诊断。无引号段 / 无 xuid / xuid 为空 -> None（调用方不得恢复）。
        /// </summary>
        public static PlayerIdentity FromConnectCommand(string cmd)
        {
            if (string.IsNullOrEmpty(cmd)) return None;

            int q1 = cmd.IndexOf('"');
            if (q1 < 0) return None;
            int q2 = cmd.LastIndexOf('"');
            if (q2 <= q1) return None;

            string payload = cmd.Substring(q1 + 1, q2 - q1 - 1);
            if (payload.Length == 0) return None;

            string[] tok = payload.Split('\\');
            string xuid = null, name = null;
            // tok[0] 是前导反斜杠产生的空串；其后成对出现 key/value。
            for (int i = 1; i + 1 < tok.Length; i += 2)
            {
                string k = tok[i].Trim().ToLowerInvariant();
                string v = tok[i + 1];
                if (k == "xuid") xuid = v;
                else if (k == "name") name = v;
            }

            xuid = Normalize(xuid);
            if (name != null) name = name.Trim();

            if (string.IsNullOrEmpty(xuid))
                return (string.IsNullOrEmpty(name)) ? None : new PlayerIdentity(IdentityKind.None, null, name);
            return new PlayerIdentity(IdentityKind.Xuid, xuid, name);
        }

        private static string Normalize(string s)
        {
            if (s == null) return null;
            s = s.Trim();
            if (s.Length == 0) return null;
            return s.ToLowerInvariant();
        }

        public override string ToString()
        {
            return "identity[" + Kind + " key=" + ShortKey + " verified=False]";
        }
    }

    /// <summary>
    /// 可恢复的玩家状态记录（**只有玩法字段**）。
    ///
    /// 设计上刻意**不包含**：Cookie / ServerTag / ClientTag / TransportKey / SendSeq /
    /// NetchanSeq / ClientReliableAck / GameState* / Snapshot* / LastRxMs / StatsChunks。
    /// 因此"旧传输密钥/序列号跨会话残留"在类型层面就无法表达 —— 新会话必须重新握手。
    /// </summary>
    public sealed class PlayerRestoreRecord
    {
        // ---- 身份（仅用于复核，恢复时**必须**再比对一次）----
        public string Xuid;
        public string Name;

        // ---- 可恢复：位置/速度/视角 ----
        public double X, Y, Z, VX, VY, VZ;
        public int Pitch, Yaw, Roll;
        public bool OnGround;

        // ---- 可恢复：瞄准（长按状态）----
        public bool Aiming;
        public double AimFraction;

        // ---- 可恢复：装备（背包决定整套 loadout；槽位索引）----
        public int Backpack;
        public int SelectedSlot;

        // ---- 记录元数据 ----
        public int Slot;
        public string ReleaseReason;
        public double ReleasedAtMs;

        /// <summary>从**已完成 connect** 的会话捕获。未 connect 的会话没有可恢复的玩法状态。</summary>
        public static PlayerRestoreRecord Capture(PlayerIdentity id, ClientSession s, string reason, double nowMs)
        {
            if (id == null || !id.HasKey) return null;
            if (s == null || s.Player == null) return null;

            PlayerRestoreRecord r = new PlayerRestoreRecord();
            r.Xuid = id.Xuid; r.Name = id.Name;
            r.X = s.Player.X; r.Y = s.Player.Y; r.Z = s.Player.Z;
            r.VX = s.Player.VX; r.VY = s.Player.VY; r.VZ = s.Player.VZ;
            r.Pitch = s.Player.Pitch; r.Yaw = s.Player.Yaw; r.Roll = s.Player.Roll;
            r.OnGround = s.Player.OnGround;
            r.Aiming = s.IsAiming; r.AimFraction = s.AimFraction;
            if (s.Equipment != null)
            {
                r.Backpack = s.Equipment.Backpack;
                r.SelectedSlot = s.Equipment.SelectedSlot;
            }
            r.Slot = s.Slot;
            r.ReleaseReason = reason;
            r.ReleasedAtMs = nowMs;
            return r;
        }

        /// <summary>
        /// 把**玩法字段**写入一个**全新**会话（新 PlayerState / 新 Equipment）。
        /// 写入前复核身份键：调用方已校验，这里再兜一道，防止误用。
        /// 明确不写：Move/Buttons/LastCommandTime/InputsProcessed（输入时序，重置）
        /// 与全部传输/会话/计时/序列字段（由新会话自己建立）。
        /// </summary>
        public bool ApplyTo(ClientSession s, PlayerIdentity id)
        {
            if (s == null || s.Player == null) return false;
            if (id == null || !id.HasKey) return false;
            if (!string.Equals(id.Xuid, Xuid, StringComparison.Ordinal)) return false;

            s.Player.X = X; s.Player.Y = Y; s.Player.Z = Z;
            s.Player.VX = VX; s.Player.VY = VY; s.Player.VZ = VZ;
            s.Player.Pitch = Pitch; s.Player.Yaw = Yaw; s.Player.Roll = Roll;
            s.Player.OnGround = OnGround;
            // 输入时序一律重置（新会话由客户端重新建立输入基线）。
            s.Player.Move = 0;
            s.Player.Buttons = 0;
            s.Player.LastCommandTime = 0;
            s.Player.InputsProcessed = 0;
            s.Player.Connected = true;

            s.IsAiming = Aiming;
            s.AimFraction = AimFraction;

            if (s.Equipment != null)
            {
                // 背包 1/2 由 SelectBackpack 重建整套 loadout（与运行期路径一致）。
                if (Backpack == 1 || Backpack == 2)
                    s.Equipment.SelectBackpack("mr 1 1 custom" + Backpack.ToString());
                if (SelectedSlot >= 0 && SelectedSlot < s.Equipment.Slots.Count)
                    s.Equipment.SelectedSlot = SelectedSlot;
            }
            return true;
        }

        public string Summary()
        {
            return "xuid=" + Xuid + " slot=" + Slot + " reason=" + ReleaseReason +
                   " pos=" + X.ToString("0.0") + "," + Y.ToString("0.0") + "," + Z.ToString("0.0") +
                   " yaw=" + Yaw + " backpack=" + Backpack;
        }
    }
}
