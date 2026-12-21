// CODOL Combat Server v0.1 -- 共享模拟层碰撞世界（静态 AABB）
//
// IPmoveWorld 的一个实现：把"世界 = 地面平面 + 一组静态轴对齐盒子"喂给 Pmove 的 SlideMove。
//
// 数据来源：_map_extract/coop_train_collision_approx.json（工程既有的近似碰撞数据：
//   ground_z / world_bounds / clips[{mid,half,name}]）。
// **这是近似**：真实碰撞在客户端是 CM_BoxTrace(0x46E780) + 地图 BSP/Clip，本工程还没有解出
// 那张数据结构；这里只能保证"不会穿墙/会落地"的量级正确，不能当逐面一致的结论。
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;

namespace Codol.Combat.Engine
{
    /// <summary>轴对齐盒子（mid = 中心，half = 半长）。</summary>
    public struct AabbBox
    {
        public PmVec Mid;
        public PmVec Half;
        public string Name;

        public AabbBox(PmVec mid, PmVec half, string name)
        {
            Mid = mid; Half = half; Name = name;
        }

        public float MinX { get { return Mid.X - Half.X; } }
        public float MaxX { get { return Mid.X + Half.X; } }
        public float MinY { get { return Mid.Y - Half.Y; } }
        public float MaxY { get { return Mid.Y + Half.Y; } }
        public float MinZ { get { return Mid.Z - Half.Z; } }
        public float MaxZ { get { return Mid.Z + Half.Z; } }
    }

    public sealed class BoxPmoveWorld : IPmoveWorld
    {
        public float GroundZ = 0f;
        public float[] WorldBounds = new float[6];   // minx,maxx,miny,maxy,minz,maxz
        public readonly List<AabbBox> Boxes = new List<AabbBox>();
        public string Source = "(built-in)";

        public void AddBox(PmVec mid, PmVec half, string name)
        {
            Boxes.Add(new AabbBox(mid, half, name));
        }

        // ------------------------------------------------ 加载

        /// <summary>从 JSON 文本加载（schema 同 coop_train_collision_approx.json）。</summary>
        public static BoxPmoveWorld LoadFromText(string text, string source)
        {
            object root = MiniJson.Parse(text);
            BoxPmoveWorld w = new BoxPmoveWorld();
            w.Source = source ?? "(text)";
            Dictionary<string, object> o = root as Dictionary<string, object>;
            if (o == null) throw new FormatException("collision json root is not an object");

            object gz;
            if (o.TryGetValue("ground_z", out gz)) w.GroundZ = (float)MiniJson.ToDouble(gz);

            object wb;
            if (o.TryGetValue("world_bounds", out wb))
            {
                List<object> arr = wb as List<object>;
                if (arr != null && arr.Count >= 6)
                    for (int i = 0; i < 6; i++) w.WorldBounds[i] = (float)MiniJson.ToDouble(arr[i]);
            }

            object clips;
            if (o.TryGetValue("clips", out clips))
            {
                List<object> arr = clips as List<object>;
                if (arr != null)
                {
                    for (int i = 0; i < arr.Count; i++)
                    {
                        Dictionary<string, object> c = arr[i] as Dictionary<string, object>;
                        if (c == null) continue;
                        PmVec mid, half;
                        if (!VecOf(c, "mid", out mid) || !VecOf(c, "half", out half)) continue;
                        object nm;
                        string name = (c.TryGetValue("name", out nm) && nm is string) ? (string)nm : ("clip" + i);
                        w.AddBox(mid, half, name);
                    }
                }
            }
            return w;
        }

        public static BoxPmoveWorld Load(string path)
        {
            return LoadFromText(File.ReadAllText(path), path);
        }

        private static bool VecOf(Dictionary<string, object> o, string key, out PmVec v)
        {
            v = PmVec.Zero;
            object raw;
            if (!o.TryGetValue(key, out raw)) return false;
            List<object> arr = raw as List<object>;
            if (arr == null || arr.Count < 3) return false;
            v = new PmVec((float)MiniJson.ToDouble(arr[0]),
                          (float)MiniJson.ToDouble(arr[1]),
                          (float)MiniJson.ToDouble(arr[2]));
            return true;
        }

        // ------------------------------------------------ 碰撞

        /// <summary>
        /// 点扫掠 vs (盒子 + 地面平面)，玩家包围盒用 Minkowski 扩张（把玩家膨胀进盒子）。
        /// 只处理轴对齐；不做上台阶。与 Pmove.SlideMove 的契约一致。
        /// </summary>
        public bool Trace(PmVec start, PmVec end, PmVec mins, PmVec maxs, out PmTrace result)
        {
            result = new PmTrace();
            result.Fraction = 1f;
            result.Normal = PmVec.Zero;
            result.EntityNum = 0x7FF;

            PmVec d = end - start;

            // ---- 地面平面（z = GroundZ）----
            float startBottom = start.Z + mins.Z;
            if (startBottom < GroundZ - 0.001f)
            {
                result.StartSolid = true;
                result.AllSolid = true;
                result.Fraction = 0f;
                return true;
            }

            float best = 1f;
            int bestEntity = 0x7FF;
            PmVec bestN = PmVec.Zero;
            bool hit = false;

            // 地面：
            float endBottom = end.Z + mins.Z;
            if (endBottom < GroundZ && d.Z < 0f)
            {
                float t = (GroundZ - startBottom) / (endBottom - startBottom);
                if (t < 0f) t = 0f;
                if (t > 1f) t = 1f;
                if (t < best) { best = t; bestN = new PmVec(0f, 0f, 1f); bestEntity = 0; hit = true; }
            }

            // ---- 盒子 ----
            for (int i = 0; i < Boxes.Count; i++)
            {
                AabbBox b = Boxes[i];
                // 扩张：玩家 [start+mins, start+maxs] 与盒子相交 ⇒ start ∈ [b.min - maxs, b.max - mins]
                float eminx = b.MinX - maxs.X, emaxx = b.MaxX - mins.X;
                float eminy = b.MinY - maxs.Y, emaxy = b.MaxY - mins.Y;
                float eminz = b.MinZ - maxs.Z, emaxz = b.MaxZ - mins.Z;

                if (start.X > eminx && start.X < emaxx && start.Y > eminy && start.Y < emaxy &&
                    start.Z > eminz && start.Z < emaxz)
                {
                    // 起点已在实心内：交给调用方处理（Pmove 会清零速度）
                    result.StartSolid = true;
                    result.AllSolid = true;
                    result.Fraction = 0f;
                    result.EntityNum = i;
                    return true;
                }

                // ---- 稳健的 slab 求交（起点贴着面、向内推进也算命中）----
                float tNear = float.NegativeInfinity, tFar = float.PositiveInfinity;
                int nearAxis = -1;
                float nearSign = 0f;
                bool miss = false;

                for (int axis = 0; axis < 3; axis++)
                {
                    float s = axis == 0 ? start.X : (axis == 1 ? start.Y : start.Z);
                    float dv = axis == 0 ? d.X : (axis == 1 ? d.Y : d.Z);
                    float lo = axis == 0 ? eminx : (axis == 1 ? eminy : eminz);
                    float hi = axis == 0 ? emaxx : (axis == 1 ? emaxy : emaxz);

                    if (Math.Abs(dv) < 1e-9f)
                    {
                        if (s <= lo || s >= hi) { miss = true; break; }
                        continue;
                    }
                    float t1 = (lo - s) / dv;
                    float t2 = (hi - s) / dv;
                    float sgn = -1f;              // 从 lo 侧进入 => 法线 -axis
                    if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; sgn = 1f; }
                    if (t1 > tNear) { tNear = t1; nearAxis = axis; nearSign = sgn; }
                    if (t2 < tFar) tFar = t2;
                    if (tNear > tFar) { miss = true; break; }
                }

                if (miss || nearAxis < 0) continue;
                if (tFar < 0f) continue;                      // 整段都在盒子后面
                if (tNear < -1e-4f) continue;                 // 起点已在盒内（且非严格内部）：不算撞入
                float frac = tNear;
                if (frac < 0f) frac = 0f;                     // 起点已贴面、向内推进
                if (frac > 1f) continue;

                if (frac >= best) continue;

                best = frac;
                bestEntity = i;
                bestN = nearAxis == 0 ? new PmVec(nearSign, 0f, 0f)
                      : nearAxis == 1 ? new PmVec(0f, nearSign, 0f)
                      : new PmVec(0f, 0f, nearSign);
                hit = true;
            }

            if (hit)
            {
                result.Fraction = best;
                result.Normal = bestN;
                result.EntityNum = bestEntity;
                return true;
            }
            result.Fraction = 1f;
            return false;
        }
    }

    /// <summary>极简 JSON 解析器（只覆盖碰撞文件用到的子集：对象/数组/数字/字符串/true/false/null）。</summary>
    internal static class MiniJson
    {
        public static double ToDouble(object o)
        {
            if (o is double) return (double)o;
            if (o is string) return double.Parse((string)o, CultureInfo.InvariantCulture);
            throw new FormatException("not a number: " + (o == null ? "null" : o.GetType().Name));
        }

        public static object Parse(string s)
        {
            int i = 0;
            object v = ParseValue(s, ref i);
            return v;
        }

        private static void SkipWs(string s, ref int i)
        {
            while (i < s.Length && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
        }

        private static object ParseValue(string s, ref int i)
        {
            SkipWs(s, ref i);
            if (i >= s.Length) throw new FormatException("unexpected end");
            char c = s[i];
            if (c == '{') return ParseObject(s, ref i);
            if (c == '[') return ParseArray(s, ref i);
            if (c == '"') return ParseString(s, ref i);
            if (c == 't') { Expect(s, ref i, "true"); return true; }
            if (c == 'f') { Expect(s, ref i, "false"); return false; }
            if (c == 'n') { Expect(s, ref i, "null"); return null; }
            return ParseNumber(s, ref i);
        }

        private static void Expect(string s, ref int i, string lit)
        {
            if (string.CompareOrdinal(s, i, lit, 0, lit.Length) != 0) throw new FormatException("expected " + lit);
            i += lit.Length;
        }

        private static Dictionary<string, object> ParseObject(string s, ref int i)
        {
            Dictionary<string, object> d = new Dictionary<string, object>(StringComparer.Ordinal);
            i++; // {
            SkipWs(s, ref i);
            if (i < s.Length && s[i] == '}') { i++; return d; }
            while (true)
            {
                SkipWs(s, ref i);
                string key = ParseString(s, ref i);
                SkipWs(s, ref i);
                if (i >= s.Length || s[i] != ':') throw new FormatException("expected ':'");
                i++;
                d[key] = ParseValue(s, ref i);
                SkipWs(s, ref i);
                if (i < s.Length && s[i] == ',') { i++; continue; }
                if (i < s.Length && s[i] == '}') { i++; break; }
                throw new FormatException("expected ',' or '}'");
            }
            return d;
        }

        private static List<object> ParseArray(string s, ref int i)
        {
            List<object> a = new List<object>();
            i++; // [
            SkipWs(s, ref i);
            if (i < s.Length && s[i] == ']') { i++; return a; }
            while (true)
            {
                a.Add(ParseValue(s, ref i));
                SkipWs(s, ref i);
                if (i < s.Length && s[i] == ',') { i++; continue; }
                if (i < s.Length && s[i] == ']') { i++; break; }
                throw new FormatException("expected ',' or ']'");
            }
            return a;
        }

        private static string ParseString(string s, ref int i)
        {
            if (s[i] != '"') throw new FormatException("expected string");
            i++;
            StringBuilder sb = new StringBuilder();
            while (i < s.Length)
            {
                char c = s[i++];
                if (c == '"') return sb.ToString();
                if (c == '\\' && i < s.Length)
                {
                    char e = s[i++];
                    switch (e)
                    {
                        case 'n': sb.Append('\n'); break;
                        case 't': sb.Append('\t'); break;
                        case 'r': sb.Append('\r'); break;
                        case '"': sb.Append('"'); break;
                        case '\\': sb.Append('\\'); break;
                        case '/': sb.Append('/'); break;
                        default: sb.Append(e); break;
                    }
                }
                else sb.Append(c);
            }
            throw new FormatException("unterminated string");
        }

        private static double ParseNumber(string s, ref int i)
        {
            int start = i;
            while (i < s.Length && ("+-0123456789.eE".IndexOf(s[i]) >= 0)) i++;
            string t = s.Substring(start, i - start);
            return double.Parse(t, CultureInfo.InvariantCulture);
        }
    }
}
