// v0.1 <-> C 引擎宿主（codol_dedi.exe, OL_BRIDGE）桥接。
//
// v0.1 保留 CODOL 线协议（握手/加解密/usercmd 解码/快照编码），
// C 宿主跑真实 PMoveSingle + CM，回传权威 playerstate。
// 报文格式与 CODOL_DEDICATED_319_20261130/src/ol_bridge.h 逐字节一致（小端）：
//   请求 28B: 'OLB1' u8 type=1, u8 client, u16 rsv, u32 time, u32 buttons,
//             u16 pitch, u16 yaw, u16 roll, u16 weapon, i8 fwd, i8 right, u16 rsv
//   应答 60B: 'OLB1' u8 type=2, u8 client, u8 alive, u8 stance, u32 cmd_time,
//             f32 origin[3], f32 vel[3], f32 view[3], f32 aim, i32 health, u32 game_state
// 默认关闭：engine_bridge = 0。
using System;
using System.Collections.Generic;
using System.Net;
using System.Net.Sockets;
using Codol.Combat.Codol;

namespace Codol.Combat.Engine
{
    public sealed class BridgeState
    {
        public int Client, Alive, Stance;
        public uint CmdTime;
        public float[] Origin = new float[3], Vel = new float[3], View = new float[3];
        public float Aim;
        public int Health;
        public uint GameState;
    }

    /// <summary>宿主 type=4 开火结果（每次真实开火一条：ol_server_fire -> ol_damage_apply 之后）。</summary>
    public sealed class BridgeFire
    {
        public int Shooter, Target, HitLoc, TargetHealth;
        public bool Hit, TargetAlive, Killed;
        public uint CmdTime, Shots;
        public float Distance;
    }

    /// <summary>宿主 type=5：引擎自建的运动快照体（含实体段）。C# 原样转发给客户端。</summary>
    public sealed class BridgeSnapshot
    {
        public int Client;
        public byte[] Body;
    }

    public sealed class EngineBridge : IDisposable
    {
        public const int FireLen = 32;
        /// <summary>已收到的开火结果（调用方自行清空）。</summary>
        public readonly List<BridgeFire> Fires = new List<BridgeFire>();
        public long FiresReceived;
        /// <summary>已收到的引擎快照体（调用方自行清空）。</summary>
        public readonly List<BridgeSnapshot> Snapshots = new List<BridgeSnapshot>();
        public long SnapshotsReceived;

        public static BridgeSnapshot DecodeSnapshot(byte[] b)
        {
            if (b == null || b.Length < 8 || BitConverter.ToUInt32(b, 0) != Magic || b[4] != 5) return null;
            int len = b[6] | (b[7] << 8);
            if (len <= 0 || 8 + len > b.Length) return null;
            BridgeSnapshot s = new BridgeSnapshot();
            s.Client = b[5];
            s.Body = new byte[len];
            Array.Copy(b, 8, s.Body, 0, len);
            return s;
        }

        public static BridgeFire DecodeFire(byte[] b)
        {
            if (b == null || b.Length < FireLen || BitConverter.ToUInt32(b, 0) != Magic || b[4] != 4) return null;
            BridgeFire f = new BridgeFire();
            f.Shooter = b[5]; f.Hit = b[6] != 0; f.Target = b[7] == 0xFF ? -1 : b[7];
            f.CmdTime = BitConverter.ToUInt32(b, 8);
            f.Distance = BitConverter.ToSingle(b, 12);
            f.HitLoc = BitConverter.ToInt32(b, 16);
            f.TargetHealth = BitConverter.ToInt32(b, 20);
            f.TargetAlive = b[24] != 0; f.Killed = b[25] != 0;
            f.Shots = BitConverter.ToUInt32(b, 28);
            return f;
        }
        public const uint Magic = 0x31424C4Fu;   // 'OLB1'
        public const int ReqLen = 28, RepLen = 60;
        private readonly UdpClient _udp;
        public long Sent, Received;

        public EngineBridge(int port)
        {
            _udp = new UdpClient(new IPEndPoint(IPAddress.Loopback, 0));
            _udp.Client.Blocking = false;
            _udp.Connect(new IPEndPoint(IPAddress.Loopback, port));
        }

        /// <summary>Move 位：1=前 2=后 4=右 8=左 -> ±127。</summary>
        public static byte[] EncodeRequest(int client, UserCommand c)
        {
            byte[] b = new byte[ReqLen];
            W32(b, 0, Magic);
            b[4] = 1; b[5] = (byte)client;
            W32(b, 8, c.Time);
            W32(b, 12, c.Buttons);
            W16(b, 16, c.Pitch); W16(b, 18, c.Yaw); W16(b, 20, c.Roll); W16(b, 22, c.Weapon);
            int fwd = ((c.Move & 1) != 0 ? 1 : 0) - ((c.Move & 2) != 0 ? 1 : 0);
            int right = ((c.Move & 4) != 0 ? 1 : 0) - ((c.Move & 8) != 0 ? 1 : 0);
            b[24] = unchecked((byte)(sbyte)(fwd * 127));
            b[25] = unchecked((byte)(sbyte)(right * 127));
            return b;
        }

        public static BridgeState DecodeReply(byte[] b)
        {
            if (b == null || b.Length < RepLen || BitConverter.ToUInt32(b, 0) != Magic || b[4] != 2) return null;
            BridgeState s = new BridgeState();
            s.Client = b[5]; s.Alive = b[6]; s.Stance = b[7];
            s.CmdTime = BitConverter.ToUInt32(b, 8);
            for (int j = 0; j < 3; j++)
            {
                s.Origin[j] = BitConverter.ToSingle(b, 12 + j * 4);
                s.Vel[j] = BitConverter.ToSingle(b, 24 + j * 4);
                s.View[j] = BitConverter.ToSingle(b, 36 + j * 4);
            }
            s.Aim = BitConverter.ToSingle(b, 48);
            s.Health = BitConverter.ToInt32(b, 52);
            s.GameState = BitConverter.ToUInt32(b, 56);
            return s;
        }

        public void Send(int client, UserCommand c)
        {
            byte[] b = EncodeRequest(client, c);
            try { _udp.Send(b, b.Length); Sent++; }
            catch (SocketException) { }   // 宿主未起：ICMP 不可达，下次再发
        }

        /// <summary>仅测试：type=3 伤害请求（宿主需设 OL_BRIDGE_TEST_DAMAGE 才受理）。</summary>
        public void SendTestDamage(int client, int amount)
        {
            byte[] b = new byte[ReqLen];
            W32(b, 0, Magic);
            b[4] = 3; b[5] = (byte)client;
            W32(b, 8, unchecked((uint)amount));
            try { _udp.Send(b, b.Length); Sent++; }
            catch (SocketException) { }
        }

        /// <summary>诊断：最近一条解码成功的应答及其原始字节。</summary>
        public BridgeState Last;
        public byte[] LastRaw;

        /// <summary>取出所有待收应答（非阻塞）。</summary>
        public List<BridgeState> Poll()
        {
            List<BridgeState> list = new List<BridgeState>();
            for (int guard = 0; guard < 256; guard++)
            {
                try
                {
                    if (_udp.Available <= 0) break;
                    IPEndPoint ep = null;
                    byte[] raw = _udp.Receive(ref ep);
                    BridgeFire f = DecodeFire(raw);
                    if (f != null) { Fires.Add(f); FiresReceived++; if (Fires.Count > 1024) Fires.RemoveAt(0); continue; }
                    BridgeSnapshot snp = DecodeSnapshot(raw);
                    if (snp != null) { Snapshots.Add(snp); SnapshotsReceived++; if (Snapshots.Count > 4096) Snapshots.RemoveAt(0); continue; }
                    BridgeState s = DecodeReply(raw);
                    if (s != null) { list.Add(s); Received++; Last = s; LastRaw = raw; }
                }
                catch (SocketException) { break; }
            }
            return list;
        }

        private static void W32(byte[] b, int o, uint v) { b[o] = (byte)v; b[o + 1] = (byte)(v >> 8); b[o + 2] = (byte)(v >> 16); b[o + 3] = (byte)(v >> 24); }
        private static void W16(byte[] b, int o, int v) { b[o] = (byte)v; b[o + 1] = (byte)(v >> 8); }

        public void Dispose() { _udp.Close(); }
    }
}
