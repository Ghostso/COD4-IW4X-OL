// CODOL Combat Server v0.1 -- 控制面 DedicatedControl（战斗服原生控制通道）
//
// 依据：CODOL-BATTLE-SERVER-REVERSE-COVERAGE-001/04_BATTLE_SERVER_CORE_ARCHITECTURE.md §7
//   · TCP 28961（客户端桥 28962）
//   · FrameMagic 'OLDC'（LE 0x43444C4F）
//   · ProtocolVersion 2
//   · Request/Response 头各 24 B
//   · MessageType：Booking=1、CaptureLoadout=2、SessionStart=3、ConfigureSession=4、
//     QueryEndpoint=5、QueryGameplayStatus=6、SetNoclip=7、UpdateLoadout=8、…、
//     RoomConnect=16…
//   · ResponseStatus：Accepted=0、InvalidMessage=1、UnsupportedMessage=2、Rejected=3
//
// ⚠ 头内字段偏移在参考文档里没有展开；本工程把它**定稿为 v1 规格**（客户端不参与
//   控制面，只有我们的大厅 control_send.py 与 C# 两端）：magic/version/type/size/
//   requestId/status/reserved（reserved = 可选共享令牌，见 control_token）。
//   两端已逐字段对拍 + 回环实测。
using System;
using System.Collections.Generic;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;
using Codol.Combat.Net;

namespace Codol.Combat.Engine
{
    public struct DedicatedControlHeader
    {
        public uint Magic;
        public ushort Version;
        public ushort Type;
        public uint Size;
        public uint RequestId;
        public uint StatusOrFlags;
        public uint Reserved;
    }

    public static class DedicatedControl
    {
        public const uint Magic = 0x43444C4Fu;      // 'OLDC' little-endian
        public const int HeaderLen = 24;
        public const ushort ProtocolVersion = 2;

        public const ushort TypeBooking = 1;
        public const ushort TypeCaptureLoadout = 2;
        public const ushort TypeSessionStart = 3;
        public const ushort TypeConfigureSession = 4;
        public const ushort TypeQueryEndpoint = 5;
        public const ushort TypeQueryGameplayStatus = 6;
        public const ushort TypeSetNoclip = 7;
        public const ushort TypeUpdateLoadout = 8;
        public const ushort TypeRoomConnect = 16;
        public const ushort TypeRoomDisconnect = 17;
        public const ushort TypeRoomSetReady = 18;
        public const ushort TypeRoomFreeze = 19;
        public const ushort TypeRoomCanonicalizeSession = 20;

        public const uint StatusAccepted = 0;
        public const uint StatusInvalidMessage = 1;
        public const uint StatusUnsupportedMessage = 2;
        public const uint StatusRejected = 3;

        public static string TypeName(ushort t)
        {
            switch (t)
            {
                case TypeBooking: return "Booking";
                case TypeCaptureLoadout: return "CaptureLoadout";
                case TypeSessionStart: return "SessionStart";
                case TypeConfigureSession: return "ConfigureSession";
                case TypeQueryEndpoint: return "QueryEndpoint";
                case TypeQueryGameplayStatus: return "QueryGameplayStatus";
                case TypeSetNoclip: return "SetNoclip";
                case TypeUpdateLoadout: return "UpdateLoadout";
                case TypeRoomConnect: return "RoomConnect";
                case TypeRoomDisconnect: return "RoomDisconnect";
                case TypeRoomSetReady: return "RoomSetReady";
                case TypeRoomFreeze: return "RoomFreeze";
                case TypeRoomCanonicalizeSession: return "RoomCanonicalizeSession";
                default: return "type" + t;
            }
        }

        public static byte[] Encode(DedicatedControlHeader h)
        {
            byte[] b = new byte[HeaderLen];
            PutU32(b, 0, h.Magic == 0 ? Magic : h.Magic);
            PutU16(b, 4, h.Version == 0 ? ProtocolVersion : h.Version);
            PutU16(b, 6, h.Type);
            PutU32(b, 8, h.Size);
            PutU32(b, 12, h.RequestId);
            PutU32(b, 16, h.StatusOrFlags);
            PutU32(b, 20, h.Reserved);
            return b;
        }

        public static bool TryDecode(byte[] b, int len, out DedicatedControlHeader h)
        {
            h = new DedicatedControlHeader();
            if (b == null || len < HeaderLen) return false;
            h.Magic = GetU32(b, 0);
            if (h.Magic != Magic) return false;
            h.Version = (ushort)GetU16(b, 4);
            h.Type = (ushort)GetU16(b, 6);
            h.Size = GetU32(b, 8);
            h.RequestId = GetU32(b, 12);
            h.StatusOrFlags = GetU32(b, 16);
            h.Reserved = GetU32(b, 20);
            return h.Version == ProtocolVersion;
        }

        public static string Hex(byte[] b, int len)
        {
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < len && i < 24; i++) sb.Append(b[i].ToString("X2"));
            return sb.ToString();
        }

        // ================= DedicatedControl 业务载荷（我们两端自定；客户端不参与）=================
        //
        // CaptureLoadout / SessionStart / UpdateLoadout 的载荷都使用同一套 loadout 记录，
        // 语义对齐报告 241 的客户端记录（2 classes × 2 weapons × (武器 + 6 附件) + 角色）。
        // 线格式（小端）：
        //   [0]    u8  version = 1
        //   [1]    u8  backpack (1..2)
        //   [2]    u8  class_count (1..2)
        //   [3]    u8  reserved
        //   [4]    u16 character_index
        //   [6]    u16 reserved
        //   [8..]  u16 character_items[12]
        //   per class:
        //     u8 weapon_count, u8 reserved[3]
        //     per weapon: u16 id, u16 clip (0xFFFF=default), u16 reserve (0xFFFF=default),
        //                 u16 attachments[6]
        public const byte LoadoutPayloadVersion = 2;      // v2 = 每武器可带名字
        public const byte LoadoutPayloadVersionLegacy = 1; // v1 = 只有 id
        private const ushort DefaultAmmo = 0xFFFF;
        /// <summary>每 class 的武器上限（编解码两端共用；超限截断并告警）。</summary>
        public const int MaxWeaponsPerClass = 8;
        /// <summary>武器名上限（v2 载荷逐把带名字）。</summary>
        public const int MaxWeaponNameLen = 31;

        public static byte[] BuildLoadoutPayload(LoadoutConfig lc)
        {
            if (lc == null) return new byte[0];
            int classes = Math.Min(2, lc.Classes.Count);
            // 有效武器：id>0 或名字非空（v2 名字可解析）。
            int[] valid = new int[classes];
            int weaponsBytes = 0;
            for (int i = 0; i < classes; i++)
            {
                int n = 0;
                foreach (LoadoutWeapon w in lc.Classes[i].Weapons)
                {
                    if (n >= MaxWeaponsPerClass) break;
                    if (w.Id <= 0 && string.IsNullOrEmpty(w.Name)) continue;
                    n++;
                    int nl = (w.Name == null) ? 0 : Math.Min(w.Name.Length, MaxWeaponNameLen);
                    weaponsBytes += 18 + 1 + nl;
                }
                valid[i] = n;
            }
            byte[] b = new byte[8 + 24 + classes * 4 + weaponsBytes];
            int o = 0;
            b[o++] = LoadoutPayloadVersion;
            b[o++] = (byte)(LoadoutConfig.NormalizeBackpack(lc.Backpack) & 0xFF);
            b[o++] = (byte)(classes & 0xFF);
            b[o++] = 0;
            PutU16(b, o, (ushort)(lc.CharacterIndex & 0xFFFF)); o += 2;
            PutU16(b, o, 0); o += 2;
            for (int i = 0; i < 12; i++) { PutU16(b, o, (ushort)(lc.CharacterItems[i] & 0xFFFF)); o += 2; }
            for (int ci = 0; ci < classes; ci++)
            {
                LoadoutClass c = lc.Classes[ci];
                b[o++] = (byte)valid[ci];
                b[o++] = 0; b[o++] = 0; b[o++] = 0;
                int written = 0;
                foreach (LoadoutWeapon w in c.Weapons)
                {
                    if (written >= MaxWeaponsPerClass) break;
                    if (w.Id <= 0 && string.IsNullOrEmpty(w.Name)) continue;
                    PutU16(b, o, (ushort)(w.Id & 0xFFFF)); o += 2;
                    PutU16(b, o, w.Clip < 0 ? DefaultAmmo : (ushort)Math.Min(w.Clip, 0xFFFE)); o += 2;
                    PutU16(b, o, w.Reserve < 0 ? DefaultAmmo : (ushort)Math.Min(w.Reserve, 0xFFFE)); o += 2;
                    for (int k = 0; k < 6; k++) { PutU16(b, o, (ushort)(w.Attachments != null ? w.Attachments[k] : 0)); o += 2; }
                    string nm = w.Name ?? "";
                    int nl = Math.Min(nm.Length, MaxWeaponNameLen);
                    b[o++] = (byte)nl;
                    for (int k = 0; k < nl; k++) b[o++] = (byte)nm[k];
                    written++;
                }
            }
            return b;
        }

        public static bool TryParseLoadoutPayload(byte[] b, int len, out LoadoutConfig lc, out string err)
        {
            lc = null; err = "";
            if (b == null || len < 8 + 24) { err = "payload too short"; return false; }
            int ver = b[0];
            if (ver != LoadoutPayloadVersion && ver != LoadoutPayloadVersionLegacy)
            { err = "payload version " + ver; return false; }
            int classes = b[2];
            if (classes > 2) { err = "class_count " + classes; return false; }
            int o = 8;
            LoadoutConfig c = new LoadoutConfig();
            c.Source = "DedicatedControl";
            c.Backpack = LoadoutConfig.NormalizeBackpack(b[1]);
            c.CharacterIndex = GetU16(b, 4);
            for (int i = 0; i < 12; i++) { c.CharacterItems[i] = GetU16(b, o); o += 2; }
            for (int ci = 0; ci < classes; ci++)
            {
                if (o + 4 > len) { err = "class header truncated"; return false; }
                int wc = b[o]; o += 4;
                if (wc > MaxWeaponsPerClass) { err = "weapon_count " + wc; return false; }
                LoadoutClass cc = new LoadoutClass();
                cc.Name = "custom" + (ci + 1);
                for (int wi = 0; wi < wc; wi++)
                {
                    if (o + 18 > len) { err = "weapon truncated"; return false; }
                    LoadoutWeapon w = new LoadoutWeapon();
                    w.Id = GetU16(b, o); o += 2;
                    ushort clip = GetU16(b, o); o += 2;
                    ushort reserve = GetU16(b, o); o += 2;
                    w.Clip = clip == DefaultAmmo ? -1 : clip;
                    w.Reserve = reserve == DefaultAmmo ? -1 : reserve;
                    for (int k = 0; k < 6; k++) { w.Attachments[k] = GetU16(b, o); o += 2; }
                    if (ver >= LoadoutPayloadVersion)
                    {
                        if (o + 1 > len) { err = "weapon name length truncated"; return false; }
                        int nl = b[o++];
                        if (nl > MaxWeaponNameLen || o + nl > len) { err = "weapon name truncated"; return false; }
                        if (nl > 0)
                        {
                            char[] ch = new char[nl];
                            for (int k = 0; k < nl; k++) ch[k] = (char)b[o + k];
                            w.Name = new string(ch);
                            o += nl;
                        }
                    }
                    if (w.Id > 0 || !string.IsNullOrEmpty(w.Name)) cc.Weapons.Add(w);
                }
                if (cc.Weapons.Count > 0) c.Classes.Add(cc);
            }
            // class_count=0 / 全部武器无效 ⇒ 允许，只同步角色字段（ApplyTo 会返回 false 但不改装备）。
            lc = c;
            return true;
        }

        private static void PutU16(byte[] b, int o, ushort v) { b[o] = (byte)v; b[o + 1] = (byte)(v >> 8); }
        private static void PutU32(byte[] b, int o, uint v)
        {
            b[o] = (byte)v; b[o + 1] = (byte)(v >> 8); b[o + 2] = (byte)(v >> 16); b[o + 3] = (byte)(v >> 24);
        }
        private static ushort GetU16(byte[] b, int o) { return (ushort)(b[o] | (b[o + 1] << 8)); }
        private static uint GetU32(byte[] b, int o)
        {
            return (uint)(b[o] | (b[o + 1] << 8) | (b[o + 2] << 16) | (b[o + 3] << 24));
        }
    }

    /// <summary>
    /// 控制面监听：TCP 28961，OLDC 24B 头。载荷布局未定稿前只做
    /// "收头 → 校验 → 记录 hex → 回 Accepted/Unsupported"，不解析业务载荷。
    /// </summary>
    public sealed class DedicatedControlServer : IDisposable
    {
        private readonly ServerConfig _cfg;
        private readonly Logger _log;
        private readonly Action<LoadoutConfig> _onLoadout;
        private TcpListener _listener;
        private Thread _accept;
        private volatile bool _stop;
        /// <summary>是否真的在监听（Start 失败时为 false，便于上层明确记录）。</summary>
        public bool Active { get; private set; }
        private readonly List<Thread> _workers = new List<Thread>();
        private int _connCount;
        private const int MaxConns = 8;
        private const int IoTimeoutMs = 3000;

        public DedicatedControlServer(ServerConfig cfg, Logger log, Action<LoadoutConfig> onLoadout)
        {
            _cfg = cfg;
            _log = log;
            _onLoadout = onLoadout;
        }

        public void Start()
        {
            if (_cfg == null || !_cfg.ControlEnable || _cfg.ControlPort <= 0) return;
            try
            {
                _listener = new TcpListener(IPAddress.Loopback, _cfg.ControlPort);
                _listener.Start();
                _stop = false;
                _accept = new Thread(AcceptLoop);
                _accept.IsBackground = true;
                _accept.Start();
                Active = true;
                _log.Info("CONTROL", "DedicatedControl 监听 127.0.0.1:" + _cfg.ControlPort +
                                     " (OLDC v" + DedicatedControl.ProtocolVersion + ", 24B 头)");
            }
            catch (Exception e)
            {
                if (_listener != null) { try { _listener.Stop(); } catch { } _listener = null; }
                _accept = null;
                Active = false;
                if (_log != null) _log.Error("CONTROL", "DedicatedControl 启动失败（控制面不可用）: " + e.Message);
            }
        }

        private void AcceptLoop()
        {
            while (!_stop)
            {
                try
                {
                    if (_listener == null || !_listener.Pending())
                    {
                        Thread.Sleep(100);
                        continue;
                    }
                    TcpClient c = _listener.AcceptTcpClient();
                    if (System.Threading.Interlocked.Increment(ref _connCount) > MaxConns)
                    {
                        System.Threading.Interlocked.Decrement(ref _connCount);
                        try { c.Close(); } catch { }
                        continue;
                    }
                    Thread t = new Thread(delegate () { HandleClient(c); });
                    t.IsBackground = true;
                    lock (_workers) { _workers.Add(t); }
                    t.Start();
                }
                catch (Exception e)
                {
                    if (!_stop && _log != null) _log.Warn("CONTROL", "accept 异常: " + e.Message);
                    Thread.Sleep(200);
                }
            }
        }

        private void HandleClient(TcpClient c)
        {
            try
            {
                c.NoDelay = true;
                c.ReceiveTimeout = IoTimeoutMs;
                c.SendTimeout = IoTimeoutMs;
                using (NetworkStream ns = c.GetStream())
                {
                    byte[] hdr = new byte[DedicatedControl.HeaderLen];
                    if (!ReadExact(ns, hdr, hdr.Length))
                    {
                        _log.Warn("CONTROL", "连接关闭/头不完整");
                        return;
                    }
                    DedicatedControlHeader h;
                    if (!DedicatedControl.TryDecode(hdr, hdr.Length, out h))
                    {
                        _log.Warn("CONTROL", "非法头: " + DedicatedControl.Hex(hdr, hdr.Length) + " -> InvalidMessage");
                        byte[] bad = DedicatedControl.Encode(new DedicatedControlHeader
                        {
                            Magic = DedicatedControl.Magic,
                            Version = DedicatedControl.ProtocolVersion,
                            Type = (ushort)(hdr[6] | (hdr[7] << 8)),
                            RequestId = (uint)(hdr[12] | (hdr[13] << 8) | (hdr[14] << 16) | (hdr[15] << 24)),
                            StatusOrFlags = DedicatedControl.StatusInvalidMessage
                        });
                        ns.Write(bad, 0, bad.Length);
                        return;
                    }
                    _log.Info("CONTROL", "RX " + DedicatedControl.TypeName(h.Type) +
                                         " v" + h.Version + " id=" + h.RequestId + " size=" + h.Size +
                                         " hex=" + DedicatedControl.Hex(hdr, hdr.Length));
                    // 可选共享令牌（control_token != 0）：请求头 reserved 必须匹配。
                    if (_cfg != null && _cfg.ControlToken != 0 && h.Reserved != _cfg.ControlToken)
                    {
                        _log.Warn("CONTROL", "令牌不匹配 -> Rejected(3)");
                        byte[] rej = DedicatedControl.Encode(new DedicatedControlHeader
                        {
                            Magic = DedicatedControl.Magic,
                            Version = DedicatedControl.ProtocolVersion,
                            Type = h.Type,
                            RequestId = h.RequestId,
                            StatusOrFlags = DedicatedControl.StatusRejected
                        });
                        ns.Write(rej, 0, rej.Length);
                        return;
                    }
                    // 载荷：已知 loadout 类型按我们两端约定的记录解析；其它类型先读掉。
                    // 超过 64KB 的声明的载荷：明确 InvalidMessage（绝不把"没读"当 Accepted）。
                    byte[] payload = null;
                    bool sizeTooLarge = h.Size > 65536;
                    if (h.Size > 0 && !sizeTooLarge)
                    {
                        payload = new byte[h.Size];
                        if (!ReadExact(ns, payload, payload.Length)) return;
                    }
                    uint status = StatusFor(h.Type);
                    if (IsLoadoutType(h.Type))
                    {
                        if (sizeTooLarge)
                        {
                            status = DedicatedControl.StatusInvalidMessage;
                            _log.Warn("CONTROL", DedicatedControl.TypeName(h.Type) +
                                                " 载荷超上限 size=" + h.Size + " -> InvalidMessage");
                        }
                        else if (payload != null && payload.Length > 0)
                        {
                            LoadoutConfig lc; string err;
                            if (DedicatedControl.TryParseLoadoutPayload(payload, payload.Length, out lc, out err))
                            {
                                status = DedicatedControl.StatusAccepted;
                                if (_onLoadout != null)
                                {
                                    try { _onLoadout(lc); }
                                    catch (Exception e) { _log.Warn("CONTROL", "应用 loadout 失败: " + e.Message); }
                                }
                            }
                            else
                            {
                                status = DedicatedControl.StatusInvalidMessage;
                                _log.Warn("CONTROL", DedicatedControl.TypeName(h.Type) + " 载荷非法: " + err);
                            }
                        }
                        else
                        {
                            status = DedicatedControl.StatusAccepted;   // 空载荷 = 查询/占位
                        }
                    }
                    byte[] rep = DedicatedControl.Encode(new DedicatedControlHeader
                    {
                        Magic = DedicatedControl.Magic,
                        Version = DedicatedControl.ProtocolVersion,
                        Type = h.Type,
                        Size = 0,
                        RequestId = h.RequestId,
                        StatusOrFlags = status
                    });
                    ns.Write(rep, 0, rep.Length);
                    ns.Flush();
                    _log.Info("CONTROL", "TX " + DedicatedControl.TypeName(h.Type) +
                                         " status=" + StatusName(status));
                }
            }
            catch (Exception e)
            {
                if (_log != null) _log.Warn("CONTROL", "会话异常: " + e.Message);
            }
            finally
            {
                try { c.Close(); } catch { }
                System.Threading.Interlocked.Decrement(ref _connCount);
                lock (_workers) { _workers.Remove(Thread.CurrentThread); }
            }
        }

        private static bool IsLoadoutType(ushort t)
        {
            return t == DedicatedControl.TypeCaptureLoadout ||
                   t == DedicatedControl.TypeSessionStart ||
                   t == DedicatedControl.TypeUpdateLoadout;
        }

        private uint StatusFor(ushort type)
        {
            switch (type)
            {
                case DedicatedControl.TypeQueryEndpoint:
                case DedicatedControl.TypeQueryGameplayStatus:
                    return DedicatedControl.StatusAccepted;
                case DedicatedControl.TypeBooking:
                case DedicatedControl.TypeConfigureSession:
                case DedicatedControl.TypeSessionStart:
                case DedicatedControl.TypeCaptureLoadout:
                case DedicatedControl.TypeUpdateLoadout:
                case DedicatedControl.TypeRoomConnect:
                case DedicatedControl.TypeRoomDisconnect:
                case DedicatedControl.TypeRoomSetReady:
                case DedicatedControl.TypeRoomFreeze:
                case DedicatedControl.TypeRoomCanonicalizeSession:
                    // 已知类型但载荷布局未定稿：明确回 Unsupported，不假装 Accepted。
                    return DedicatedControl.StatusUnsupportedMessage;
                default:
                    return DedicatedControl.StatusUnsupportedMessage;
            }
        }

        private static string StatusName(uint s)
        {
            switch (s)
            {
                case DedicatedControl.StatusAccepted: return "Accepted(0)";
                case DedicatedControl.StatusInvalidMessage: return "InvalidMessage(1)";
                case DedicatedControl.StatusUnsupportedMessage: return "Unsupported(2)";
                case DedicatedControl.StatusRejected: return "Rejected(3)";
                default: return s.ToString();
            }
        }

        private static bool ReadExact(NetworkStream ns, byte[] buf, int len)
        {
            int got = 0;
            while (got < len)
            {
                int n = ns.Read(buf, got, len - got);
                if (n <= 0) return false;
                got += n;
            }
            return true;
        }

        public void Dispose()
        {
            _stop = true;
            Active = false;
            if (_listener != null) { try { _listener.Stop(); } catch { } _listener = null; }
            if (_accept != null) { try { _accept.Join(500); } catch { } _accept = null; }
            Thread[] ws;
            lock (_workers) { ws = _workers.ToArray(); }
            long deadline = Environment.TickCount + 1000;
            foreach (Thread t in ws)
            {
                int left = (int)(deadline - Environment.TickCount);
                if (left <= 0) break;
                try { if (t != null && t.IsAlive) t.Join(Math.Min(left, 250)); } catch { }
            }
        }
    }
}
