// CODOL Combat Server v0.1 -- 日志（控制台 + 文件）
//
// 参考 CoD4x_Server 的"分类 + 时间戳"日志形态（Com_Printf / SV_Printf），
// 但为独立实现；不复制其代码。
using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

namespace Codol.Combat.Net
{
    public enum LogLevel { Trace = 0, Debug = 1, Info = 2, Warn = 3, Error = 4 }

    public sealed class Logger : IDisposable
    {
        private readonly object _gate = new object();
        private StreamWriter _file;
        public LogLevel MinLevel = LogLevel.Info;
        public bool Echo = true;
        public int Count;

        public Logger(string filePath)
        {
            if (filePath != null)
            {
                string dir = Path.GetDirectoryName(Path.GetFullPath(filePath));
                if (dir != null && dir.Length > 0 && !Directory.Exists(dir)) Directory.CreateDirectory(dir);
                _file = new StreamWriter(filePath, true, new UTF8Encoding(false));
                _file.AutoFlush = true;
            }
        }

        public void Write(LogLevel lvl, string category, string message)
        {
            if (lvl < MinLevel) return;
            string line = string.Format("[{0}] {1,-5} {2,-8} {3}",
                DateTime.Now.ToString("HH:mm:ss.fff"), Level(lvl), category, message);
            lock (_gate)
            {
                Count++;
                if (Echo)
                {
                    try { Console.Out.WriteLine(line); } catch { }
                }
                if (_file != null)
                {
                    try { _file.WriteLine(line); } catch { }
                }
            }
        }

        private static string Level(LogLevel l)
        {
            switch (l)
            {
                case LogLevel.Trace: return "TRACE";
                case LogLevel.Debug: return "DEBUG";
                case LogLevel.Warn: return "WARN";
                case LogLevel.Error: return "ERROR";
                default: return "INFO";
            }
        }

        public void Trace(string c, string m) { Write(LogLevel.Trace, c, m); }
        public void Debug(string c, string m) { Write(LogLevel.Debug, c, m); }
        public void Info(string c, string m) { Write(LogLevel.Info, c, m); }
        public void Warn(string c, string m) { Write(LogLevel.Warn, c, m); }
        public void Error(string c, string m) { Write(LogLevel.Error, c, m); }

        public void Dispose()
        {
            lock (_gate)
            {
                if (_file != null) { try { _file.Flush(); _file.Close(); } catch { } _file = null; }
            }
        }
    }

    public static class Hex
    {
        public static string Dump(byte[] b) { return Dump(b, 0, b.Length); }

        public static string Dump(byte[] b, int off, int count)
        {
            if (b == null) return "(null)";
            int n = Math.Min(count, b.Length - off);
            if (n < 0) n = 0;
            StringBuilder sb = new StringBuilder(n * 3);
            for (int i = 0; i < n; i++)
            {
                if (i > 0) sb.Append(' ');
                sb.Append(b[off + i].ToString("x2"));
            }
            return sb.ToString();
        }
    }
}
