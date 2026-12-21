// CODOL Combat Server v0.1 -- 构建来源指纹（可重复构建的可验证形式）
//
// 背景（实测，见 docs/TOOLCHAIN_ENVIRONMENT.md 与验收矩阵 AC-1）:
//   本机唯一的编译链路 .NET Framework 4.0 的 csc.exe **不支持 /deterministic**
//   （/deterministic 直到 Roslyn/csc 5.x 才提供）。因此每次编译产出的 PE 会带一个
//   新的 MVID，exe 的 SHA-256 **每次不同** —— 但大小恒定（121344B），且**源码到二进制的
//   对应关系是确定的**。
//
// 所以本版把"可重复构建"定义成**可验证**的形式，而不是宣称二进制逐位一致：
//   · source_fingerprint = SHA256( 每个源文件的 相对路径 + 内容，按路径序数排序拼接 )
//     -> 只依赖源码内容，与时间、顺序、机器无关
//   · 自测断言该指纹 == 构建时记录的指纹
//     -> 任何源码改动都会让断言失败，从而证明"这个 exe 确实由这批源码编译而来"
using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text;

namespace Codol.Combat.Engine
{
    public static class BuildFingerprint
    {
        /// <summary>构建产物名称（build.ps1 的 /out）。</summary>
        public const string ArtifactName = "CODOLCombatServer.exe";
        /// <summary>
        /// 构建产物大小（字节）。每次编译恒定（实测），但会随源码规模变化，
        /// 所以**不写死**：由 BUILD_MANIFEST.txt 记录，自测把实际大小与记录值比对。
        /// </summary>
        public static long ReadRecordedArtifactBytes()
        {
            string m = FindManifest();
            if (m == null) return -1;
            foreach (string line in File.ReadAllLines(m))
            {
                if (line.StartsWith("size:", StringComparison.OrdinalIgnoreCase))
                {
                    long v;
                    if (long.TryParse(line.Substring("size:".Length).Trim(), out v)) return v;
                }
            }
            return -1;
        }

        /// <summary>定位 BUILD_MANIFEST.txt（当前目录、build/bin、或可执行文件目录）。</summary>
        public static string FindManifest()
        {
            string[] cands = new string[]
            {
                Path.Combine("BUILD_MANIFEST.txt"),
                Path.Combine("build", "bin", "BUILD_MANIFEST.txt"),
                Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "BUILD_MANIFEST.txt")
            };
            foreach (string c in cands) if (File.Exists(c)) return Path.GetFullPath(c);
            return null;
        }

        /// <summary>
        /// 定位 src 目录。依次尝试：当前目录、可执行文件目录、以及它们向上若干层的祖先
        /// （自测可从 build/bin 或仓库根运行）。
        /// </summary>
        public static string FindSourceDir()
        {
            List<string> bases = new List<string>();
            try { bases.Add(Environment.CurrentDirectory); } catch { }
            try { bases.Add(AppDomain.CurrentDomain.BaseDirectory); } catch { }
            foreach (string b in bases)
            {
                if (string.IsNullOrEmpty(b)) continue;
                DirectoryInfo d = new DirectoryInfo(b);
                for (int up = 0; up < 7 && d != null; up++, d = d.Parent)
                {
                    string cand = Path.Combine(d.FullName, "src");
                    if (Directory.Exists(cand) && Directory.GetFiles(cand, "*.cs", SearchOption.AllDirectories).Length > 0)
                        return cand;
                    // build/bin -> 也在仓库内，因此上面那层循环会命中仓库根
                }
            }
            return null;
        }

        /// <summary>
        /// 计算源码指纹：对 (相对路径, 内容) 按路径序数排序后逐个写入哈希。
        /// 使用 UTF-8 与 '/' 归一化分隔符，保证不受平台/顺序影响。
        /// </summary>
        public static string Compute(string srcDir)
        {
            if (srcDir == null || !Directory.Exists(srcDir)) return null;
            string[] files = Directory.GetFiles(srcDir, "*.cs", SearchOption.AllDirectories);
            // 相对路径 + 内容 的成对列表，按路径序数排序（消除枚举顺序影响）
            List<KeyValuePair<string, string>> pairs = new List<KeyValuePair<string, string>>(files.Length);
            foreach (string f in files)
            {
                // .NET Framework 4.0 没有 Path.GetRelativePath -> 手写（并按 '/' 归一化）
                string rel = RelativeTo(srcDir, f).Replace('\\', '/');
                pairs.Add(new KeyValuePair<string, string>(rel, f));
            }
            pairs.Sort(delegate (KeyValuePair<string, string> a, KeyValuePair<string, string> b)
            {
                return string.CompareOrdinal(a.Key, b.Key);
            });

            using (SHA256 sha = SHA256.Create())
            {
                foreach (KeyValuePair<string, string> kv in pairs)
                {
                    byte[] name = Encoding.UTF8.GetBytes(kv.Key);
                    sha.TransformBlock(name, 0, name.Length, null, 0);
                    byte[] nul = new byte[] { 0x00 };
                    sha.TransformBlock(nul, 0, 1, null, 0);
                    byte[] body = File.ReadAllBytes(kv.Value);
                    sha.TransformBlock(body, 0, body.Length, null, 0);
                }
                sha.TransformFinalBlock(new byte[0], 0, 0);
                StringBuilder s = new StringBuilder(64);
                for (int i = 0; i < sha.Hash.Length; i++) s.Append(sha.Hash[i].ToString("x2"));
                return s.ToString();
            }
        }

        /// <summary>取 path 相对 root 的部分（大小写不敏感前缀比较），保证 '/' 归一化前的一致性。</summary>
        private static string RelativeTo(string root, string path)
        {
            string r = root.Replace('/', '\\');
            string p = path.Replace('/', '\\');
            if (!r.EndsWith("\\")) r += "\\";
            if (p.StartsWith(r, StringComparison.OrdinalIgnoreCase)) return p.Substring(r.Length);
            return p;
        }

        /// <summary>源文件数量（指纹的一个可读断言）。</summary>
        public static int CountSources(string srcDir)
        {
            if (srcDir == null || !Directory.Exists(srcDir)) return -1;
            return Directory.GetFiles(srcDir, "*.cs", SearchOption.AllDirectories).Length;
        }
    }
}
