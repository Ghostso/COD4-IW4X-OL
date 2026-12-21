// CODOL Combat Server v0.1 -- 客户端会话（握手/密钥/命令/快照）
//
// 分层参考 CoD4x_Server 的 sv_client.c 客户端槽位生命周期（CS_FREE -> CS_CONNECTED ->
// CS_ACTIVE），但状态迁移与全部协议细节都来自 CODOL 实机抓包，不是 CoD4x。
//
// 逐条对齐的参考实现: REF_LOBBY_KIT/battle_server.py（Python，基准自测全绿）。
using System;
using System.Collections.Generic;
using System.Text;
using Codol.Combat.Codol;
using Codol.Combat.Crypto;
using Codol.Combat.Net;

namespace Codol.Combat.Engine
{
    /// <summary>会话状态（对应 CoD4x 的 clientState_t 形态）。</summary>
    public enum SessionState
    {
        Free = 0,
        CookieSent = 1,
        TransportReady = 2,   // 密钥已派生，可收数据帧
        Connected = 3,        // 已收到 OOB connect
        Active = 4            // 已下发 game state / 快照
    }

    /// <summary>可注入时钟，便于离线自测用确定性时间。</summary>
    public interface IClock
    {
        double NowSeconds { get; }
    }

    public sealed class SystemClock : IClock
    {
        private readonly DateTime _t0 = DateTime.UtcNow;
        public double NowSeconds { get { return (DateTime.UtcNow - _t0).TotalSeconds; } }
    }

    /// <summary>可手动推进的时钟（离线自测用：让调度器能在毫秒内"走完"几秒）。</summary>
    public sealed class ManualClock : IClock
    {
        private double _t;
        public ManualClock(double startSeconds) { _t = startSeconds; }
        public double NowSeconds { get { return _t; } }
        public void Advance(double seconds) { _t += seconds; }
    }

    public sealed class ClientSession
    {
        public readonly string PeerKey;
        public readonly string PeerIp;
        public readonly int PeerPort;
        public readonly int Slot;

        public SessionState State = SessionState.Free;

        // ---- 身份 / 重连（身份来自 OOB connect 的 `\xuid\`，属客户端自述）----
        /// <summary>connect 命令解析出的身份；未 connect 时为 null。任何恢复都必须以它为键。</summary>
        public PlayerIdentity Identity;
        /// <summary>本会话是否应用了重连状态记录（仅用于日志/测试可观测性）。</summary>
        public bool Restored;

        // ---- 握手 ----
        public byte[] Cookie;                  // 38B
        public ushort ServerTag;
        public ushort ClientTag;
        public byte[] TransportKey;            // 24B (前 16B 用于 AES 流, 全部用于 HMAC)
        public double CookieTimeMs;

        // ---- 数据帧计数 ----
        public ushort SendSeq;
        public uint NetchanSeq = 1;
        public uint ClientMessageAck;

        // ---- 调度 ----
        public bool ConnectDone;
        public int GameStateAttempts;
        public double GameStateDueMs = -1;
        public bool GameStateSent;
        public bool GameStateLoading;
        public bool Cancelled;
        public double SnapshotDueMs = -1;
        public bool SnapshotSent;
        public bool ClientEntered;
        /// <summary>客户端已 ack 过首个快照序号（仅记录，**不**代表已进世界）。</summary>
        public bool ClientAckSeen;
        public bool Stage6Reached;   // [CLIENT-AUTH] 客户端加载完成(stage 6)；之后才省略位置交给客户端预测
        public double ClientEnteredMs = -1;  // [CLIENT-AUTH] 客户端确认入场的时刻；延迟 1s 后才开始省略位置
        public bool SnapshotResetPending;    // [SEQ-FIX 2026-10-17] stage 6 后首个确认包到达前暂停下发快照，避免条目(29)确认卡住
        public uint FirstSnapshotSeq;
        public int SnapshotAttempts;
        public double SnapshotEpochMs = -1;
        public double LastRxMs;
        // ---- 进场 blob（snapv00.bin）：snap_prime_n.txt>0 时前 N 帧原样重放 ----
        // 实测机制（memory codol-snapshot-type0-wire-format-and-black-screen）：这份线上帧
        // 把客户端 clientState 9(CA_PRIMED)→10(CA_ACTIVE)。-1=未加载，0=关闭，>0=剩余帧数。
        public int PrimeLeft = -1;
        public byte[][] PrimeBlobs;

        /// <summary>
        /// 本会话在快照 Section 4（clientInfo）里的外观条目与发送基线。
        /// 新一局/换图时客户端 clientState 被清零 -> ResetForNewRound 里 ResetBaseline()。
        /// </summary>
        public global::Codol.Combat.Codol.ClientInfoState ClientInfo;
        /// <summary>外观无效（modelIndex/角色 id/team 等）只告警一次，避免每帧刷日志。</summary>
        public bool ClientInfoInvalidLogged;

        // ---- 客户端命令 ----
        public uint ClientReliableAck;
        public string ClientReliableCommand = "";
        public uint ProcessedInputTime = 1000;
        public int InputPackets;
        public bool Ready;
        public Dictionary<uint, UserCommand> InputBaselines = new Dictionary<uint, UserCommand>();

        // ---- 战斗状态 ----
        public PlayerState Player;
        public Equipment Equipment;
        public bool IsAiming;
        public double AimFraction;

        // ---- 客户端统计上传 ----
        public byte[] ClientStats;
        public HashSet<int> StatsChunks;
        public bool StatsSaved;

        public ClientSession(string ip, int port, int slot, PlayerState player)
            : this(ip, port, slot, player, null)
        {
        }        public ClientSession(string ip, int port, int slot, PlayerState player, WeaponRegistry registry)
        {
            PeerIp = ip; PeerPort = port; Slot = slot;
            PeerKey = ip + ":" + port.ToString();
            Player = player;
            Equipment = new Equipment(registry);
            ClientInfo = new global::Codol.Combat.Codol.ClientInfoState();
            ClientInfo.ClientNum = slot;
        }

        public bool HasTransport { get { return TransportKey != null && Cookie != null; } }

        /// <summary>
        /// ★ 2026-12-11：把本会话复位成"新一局/换图重连"的干净加载态，但保留传输层
        /// (TransportKey/Cookie/Slot/Entity/ClientTag/ServerTag)。用于同一 peer 换 clientTag
        /// 重连或换图重开。旧代码只重置 9 个字段，漏掉 GameStateAttempts 等 →
        /// 上一局已尝试 5 次的会话撞 `GameStateAttempts>=5` 早退，新一局永远拿不到 gamestate。
        /// </summary>
        public void ResetForNewRound()
        {
            ConnectDone = false;
            GameStateAttempts = 0;
            GameStateDueMs = -1;
            GameStateSent = false;
            GameStateLoading = false;
            Cancelled = false;
            SnapshotDueMs = -1;
            SnapshotSent = false;
            ClientEntered = false;
            ClientAckSeen = false;
            Stage6Reached = false;
            ClientEnteredMs = -1;
            SnapshotResetPending = false;
            FirstSnapshotSeq = 0;
            SnapshotAttempts = 0;
            SnapshotEpochMs = -1;
            ClientReliableAck = 0;
            ClientReliableCommand = "";
            ProcessedInputTime = 1000;
            InputPackets = 0;
            Ready = false;
            // 新一局重新播进场 blob（-1 = 下次出快照时重新读 snap_prime_n.txt / snapv00）
            PrimeLeft = -1;
            PrimeBlobs = null;
            // 新一局客户端 clientState 会被清零（报告 426）-> 外观基线回到"从未发送"。
            if (ClientInfo != null) ClientInfo.ResetBaseline();
            ClientInfoInvalidLogged = false;
            Ready = false;
            SendSeq = 0;
            NetchanSeq = 1;
            ClientMessageAck = 0;
            if (InputBaselines != null) InputBaselines.Clear();
            IsAiming = false;
            AimFraction = 0;
        }
    }
}
