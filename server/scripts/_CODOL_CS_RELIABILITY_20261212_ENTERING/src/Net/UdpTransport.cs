// CODOL Combat Server v0.1 -- UDP 传输层
//
// 分层参考 CoD4x_Server 的 net-address / 无连接 UDP 通道形态，但为独立实现。
// ★ 刻意**不**设置 SO_REUSEADDR：参考实现有实测事故（多个战斗服同时绑同一端口，
//   旧进程抢包导致"客户端一直等待连接"）。重复绑定必须直接失败。
using System;
using System.Net;
using System.Net.Sockets;

namespace Codol.Combat.Net
{
    public sealed class UdpTransport : IDisposable
    {
        private Socket _sock;
        private readonly Logger _log;
        public readonly IPEndPoint LocalEndPoint;
        public bool Bound { get; private set; }

        public UdpTransport(string bind, int port, Logger log)
        {
            _log = log;
            IPAddress addr;
            if (!IPAddress.TryParse(bind, out addr))
                throw new ArgumentException("绑定地址非法: " + bind);
            LocalEndPoint = new IPEndPoint(addr, port);
        }

        public void Bind()
        {
            _sock = new Socket(AddressFamily.InterNetwork, SocketType.Dgram, ProtocolType.Udp);
            _sock.ExclusiveAddressUse = true;   // 等价于"不允许其它进程复用"
            try
            {
                _sock.Bind(LocalEndPoint);
            }
            catch (Exception e)
            {
                _sock.Close();
                _sock = null;
                throw new InvalidOperationException("绑定 " + LocalEndPoint + " 失败: " + e.Message +
                    " —— 是否还有旧战斗服占着该端口?", e);
            }
            _sock.ReceiveTimeout = 1;
            Bound = true;
            _log.Info("NET", "已监听 UDP " + LocalEndPoint);
        }

        /// <summary>非阻塞接收；没有包返回 false。</summary>
        public bool TryReceive(int maxBytes, out byte[] data, out string ip, out int port)
        {
            data = null; ip = null; port = 0;
            if (_sock == null) return false;
            try
            {
                EndPoint from = new IPEndPoint(IPAddress.Any, 0);
                byte[] buf = new byte[maxBytes];
                int n = _sock.ReceiveFrom(buf, ref from);
                byte[] d = new byte[n];
                Buffer.BlockCopy(buf, 0, d, 0, n);
                data = d;
                IPEndPoint ep = (IPEndPoint)from;
                ip = ep.Address.ToString();
                port = ep.Port;
                return true;
            }
            catch (SocketException se)
            {
                if (se.SocketErrorCode == SocketError.TimedOut ||
                    se.SocketErrorCode == SocketError.WouldBlock) return false;
                _log.Error("NET", "recv 异常: " + se.Message);
                return false;
            }
            catch (ObjectDisposedException)
            {
                return false;
            }
        }

        public void Send(byte[] data, string ip, int port)
        {
            if (_sock == null) return;
            IPAddress addr;
            if (!IPAddress.TryParse(ip, out addr)) return;
            try
            {
                _sock.SendTo(data, new IPEndPoint(addr, port));
            }
            catch (Exception e)
            {
                _log.Warn("NET", "send 到 " + ip + ":" + port + " 失败: " + e.Message);
            }
        }

        public void Dispose()
        {
            if (_sock != null)
            {
                try { _sock.Close(); } catch { }
                _sock = null;
            }
            Bound = false;
        }
    }
}
