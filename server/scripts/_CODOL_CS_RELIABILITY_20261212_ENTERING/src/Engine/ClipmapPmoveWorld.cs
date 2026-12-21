// CODOL Combat Server v0.1 -- 地图 ClipMap 碰撞世界（真实 brush 平面）
//
// 数据：config/maps/coop_train_clipmap.json（由 CODOL_SERVER_319_20261021/tools/export_clipmap_zone.py
// 从 _map_extract/coop_train_zone.bin 解出；plane 表来自 3.19 zone，法线做过 |n|≈1 自检）。
//
// 本实现做两件事：
//   1. 有 side 列表的 brush → **按平面做凸体扫掠**（cbrush_t 的真实几何）。
//   2. 没有 side 列表的 brush → 用它的精确 AABB（bounds）做盒子扫掠。
//
// 必须说清楚的边界（不得当成"地图碰撞已完成"）：
//   · 这份 clipmap 是 **clip 体积**（playerclip 等）。已解出的 8 个 brush 的平面全都 z 分量为 0，
//     即它们是"无限高的竖直棱柱"；地图的可走表面/地形不在这份数据里。
//   · 因此默认还需要一个地面平面兜底（ground_z），否则玩家会一直下落。
//   · mp_firingrange 的 brush 表尚未解出（只定位到 7587 planes / 18770 brushsides）。
using System;
using System.Collections.Generic;
using System.IO;

namespace Codol.Combat.Engine
{
    /// <summary>clipmap 里的一条平面：n·p = d（brush 自己的模型空间；brushmodel 需要加 origin 平移）。</summary>
    public struct ClipPlane
    {
        public PmVec N;
        public float D;
    }

    /// <summary>一个 brush：要么有平面（精确），要么只有 AABB（fallback）。</summary>
    public sealed class ClipBrush
    {
        public int Index;
        public PmVec Origin;              // script_brushmodel 的 origin；世界 brush 为 0
        public List<ClipPlane> Planes;    // 可能为空
        public PmVec BoundsMid;
        public PmVec BoundsHalf;
        public int Contents;
        public string Name;
        /// <summary>动态 brush 开关（门/升降台被移出世界时置 false；引擎侧对应 0x43EB70 删除）。</summary>
        public bool Enabled = true;
    }

    public sealed class ClipmapPmoveWorld : IPmoveWorld
    {
        public readonly List<ClipBrush> Brushes = new List<ClipBrush>();
        public float GroundZ = 0f;
        public bool HasGround;
        public string Source = "(built-in)";
        public int PlaneBrushCount;
        public int BoxBrushCount;

        /// <summary>type-15 clipmap 的 terrain 三角形碰撞（wave3）。</summary>
        public TerrainMesh Terrain;

        public sealed class TerrainMesh
        {
            public PmVec[] V;
            public int[] T;
            public int[] Order;
            public TNode[] Nodes;
            public int NodeCount;
            public PmVec BoundsMin, BoundsMax;
        }

        public sealed class TNode
        {
            public PmVec Min, Max;
            public int Left, Right, First, Count;
        }

        /// <summary>
        /// 参与玩家移动碰撞的 contents mask（默认 0x02814011 = 客户端 0x0054258D 的实参）。
        /// brush.contents &amp; ContentsMask == 0 的 brush 直接跳过（例如 cqb_gate_clip 的
        /// 0x08028C0 只挡子弹）。设成 ClipContents.All 即旧行为（所有 brush 都挡）；
        /// 设成 0 即什么都挡不住（用于"只看 StartSolid"的用法）。
        /// </summary>
        public int ContentsMask = ClipContents.PlayerSolid;

        /// <summary>上一次 Trace 中被 contents 过滤掉的 brush 数（诊断用）。</summary>
        public int LastTraceContentsSkips { get; private set; }

        /// <summary>按当前 mask 会挡玩家的 brush 数（日志用）。</summary>
        public int BlockingBrushCount(int mask)
        {
            int n = 0;
            for (int i = 0; i < Brushes.Count; i++)
                if (Brushes[i].Enabled && ClipContents.Blocks(Brushes[i].Contents, mask)) n++;
            return n;
        }

        /// <summary>
        /// 动态 brush 开关（门打开/关闭、升降台移出世界）。引擎侧对应 0x43EA00 插入 / 0x43EB70 删除；
        /// 本实现保留 brush 与树位置，只在 trace/点内容/统计里跳过（bounds 不变，无需 refit）。
        /// </summary>
        public void SetBrushEnabled(int index, bool enabled)
        {
            if (index < 0 || index >= Brushes.Count) return;
            Brushes[index].Enabled = enabled;
        }

        // ------------------------------------------------ 加速结构（BVH over brush AABB）
        //
        // 这是**纯 cull**：只决定"哪些 brush 需要逐个测"，不改变任何碰撞结果
        // （自测 O 会用随机射线与全量遍历逐条比对）。
        // 为什么不用 zone 里的 cLeafBrushNode_s：coop_train 的 30 个节点全是叶子
        // （axis=0、leafBrushCount 1~2、data 里是 -1 标记），没有子节点区间；
        // 引擎在加载时本来就是按 brush 包围盒建树的，这里做的是同一件事。
        private struct CNode { public PmVec Min; public PmVec Max; public int Left, Right, First, Count; }

        private CNode[] _nodes;
        private int _nodeCount;
        private int[] _order;
        private int[] _parent;
        private int[] _leafOf;
        private bool _treeDirty = true;
        private readonly List<int> _visit = new List<int>();
        private readonly int[] _stack = new int[256];
        private int _nodeVisits;

        /// <summary>关掉树（自测对照用）：等价于旧的"遍历全部 brush"。</summary>
        public bool DisableTree;

        public int TreeNodes { get { return _nodeCount; } }
        public int TreeBrushes { get { return _order == null ? 0 : _order.Length; } }
        public int LastTraceNodeVisits { get; private set; }
        public int LastTraceBrushVisits { get; private set; }

        /// <summary>提前建树（日志/自测用；正常由第一次 Trace 惰性触发）。</summary>
        public void EnsureTree()
        {
            if (_treeDirty) BuildTree();
        }

        /// <summary>强制重建（批量移动 brush 后，或怀疑树退化时）。</summary>
        public void RebuildTree()
        {
            _treeDirty = true;
            BuildTree();
        }

        /// <summary>
        /// brushmodel 移动（门/升降台/可动实体）：只改 origin，并沿树路径**重算包围盒**（BVH refit），
        /// 不重建树。结构仍是保守正确的（节点盒只会变大/收缩到真实盒，永远不会漏掉 brush）。
        /// 长时间乱移会让树变不平衡——批量移动后调用 <see cref="RebuildTree"/> 即可。
        /// </summary>
        public void MoveBrush(int index, PmVec newOrigin)
        {
            if (index < 0 || index >= Brushes.Count) return;
            EnsureTree();
            Brushes[index].Origin = newOrigin;
            if (_nodeCount == 0 || _leafOf == null) return;
            int leaf = _leafOf[index];
            if (leaf < 0) return;
            RecomputeLeafBounds(leaf);
            int p = _parent[leaf];
            while (p >= 0) { RecomputeInternalBounds(p); p = _parent[p]; }
        }

        private void RecomputeLeafBounds(int ni)
        {
            CNode nd = _nodes[ni];
            PmVec mn = new PmVec(float.MaxValue, float.MaxValue, float.MaxValue);
            PmVec mx = new PmVec(float.MinValue, float.MinValue, float.MinValue);
            for (int k = nd.First; k < nd.First + nd.Count; k++)
            {
                PmVec a, b;
                BrushWorldBounds(Brushes[_order[k]], out a, out b);
                mn.X = Math.Min(mn.X, a.X); mn.Y = Math.Min(mn.Y, a.Y); mn.Z = Math.Min(mn.Z, a.Z);
                mx.X = Math.Max(mx.X, b.X); mx.Y = Math.Max(mx.Y, b.Y); mx.Z = Math.Max(mx.Z, b.Z);
            }
            _nodes[ni].Min = mn;
            _nodes[ni].Max = mx;
        }

        private void RecomputeInternalBounds(int ni)
        {
            CNode nd = _nodes[ni];
            if (nd.Left < 0) { RecomputeLeafBounds(ni); return; }
            CNode l = _nodes[nd.Left], r = _nodes[nd.Right];
            _nodes[ni].Min = new PmVec(Math.Min(l.Min.X, r.Min.X), Math.Min(l.Min.Y, r.Min.Y), Math.Min(l.Min.Z, r.Min.Z));
            _nodes[ni].Max = new PmVec(Math.Max(l.Max.X, r.Max.X), Math.Max(l.Max.Y, r.Max.Y), Math.Max(l.Max.Z, r.Max.Z));
        }

        private const int MaxLeaf = 4;
        private const int MaxDepth = 24;

        private sealed class CenterComparer : IComparer<int>
        {
            public ClipmapPmoveWorld W;
            public int Axis;
            public int Compare(int a, int b)
            {
                PmVec ba, bb;
                PmVec ma, mb, xa, xb;
                W.BrushWorldBounds(W.Brushes[a], out ma, out xa);
                W.BrushWorldBounds(W.Brushes[b], out mb, out xb);
                ba = (ma + xa) * 0.5f;
                bb = (mb + xb) * 0.5f;
                float ca = Axis == 0 ? ba.X : (Axis == 1 ? ba.Y : ba.Z);
                float cb = Axis == 0 ? bb.X : (Axis == 1 ? bb.Y : bb.Z);
                return ca < cb ? -1 : (ca > cb ? 1 : 0);
            }
        }

        private bool BrushWorldBounds(ClipBrush b, out PmVec mn, out PmVec mx)
        {
            PmVec h = b.BoundsHalf;
            if (h.X <= 0f || h.Y <= 0f || h.Z <= 0f)
            {
                // 没有 bounds 的 brush：给一个"无限大"盒，保证永远被访问到
                mn = new PmVec(-1e9f, -1e9f, -1e9f);
                mx = new PmVec(1e9f, 1e9f, 1e9f);
                return false;
            }
            PmVec c = b.BoundsMid + b.Origin;
            mn = new PmVec(c.X - h.X, c.Y - h.Y, c.Z - h.Z);
            mx = new PmVec(c.X + h.X, c.Y + h.Y, c.Z + h.Z);
            return true;
        }

        private void BuildTree()
        {
            _treeDirty = false;
            int n = Brushes.Count;
            _order = new int[n];
            _parent = new int[n];
            _leafOf = new int[n];
            for (int i = 0; i < n; i++) { _order[i] = i; _parent[i] = -1; _leafOf[i] = -1; }
            _nodes = new CNode[Math.Max(1, 2 * n)];
            _nodeCount = 0;
            if (n > 0) BuildNode(0, n, 0);
        }

        private int BuildNode(int first, int count, int depth)
        {
            PmVec mn = new PmVec(float.MaxValue, float.MaxValue, float.MaxValue);
            PmVec mx = new PmVec(float.MinValue, float.MinValue, float.MinValue);
            for (int k = first; k < first + count; k++)
            {
                PmVec a, b;
                BrushWorldBounds(Brushes[_order[k]], out a, out b);
                mn.X = Math.Min(mn.X, a.X); mn.Y = Math.Min(mn.Y, a.Y); mn.Z = Math.Min(mn.Z, a.Z);
                mx.X = Math.Max(mx.X, b.X); mx.Y = Math.Max(mx.Y, b.Y); mx.Z = Math.Max(mx.Z, b.Z);
            }

            int ni = _nodeCount++;
            _nodes[ni].Min = mn;
            _nodes[ni].Max = mx;
            _nodes[ni].First = first;
            _nodes[ni].Count = count;
            _nodes[ni].Left = -1;
            _nodes[ni].Right = -1;

            if (count <= MaxLeaf || depth >= MaxDepth)
            {
                for (int k = first; k < first + count; k++) _leafOf[_order[k]] = ni;
                return ni;
            }

            float dx = mx.X - mn.X, dy = mx.Y - mn.Y, dz = mx.Z - mn.Z;
            CenterComparer cmp = new CenterComparer();
            cmp.W = this;
            cmp.Axis = (dx >= dy && dx >= dz) ? 0 : (dy >= dz ? 1 : 2);
            Array.Sort(_order, first, count, cmp);

            int mid = count / 2;
            _nodes[ni].Count = 0;
            _nodes[ni].Left = BuildNode(first, mid, depth + 1);
            _nodes[ni].Right = BuildNode(first + mid, count - mid, depth + 1);
            _parent[_nodes[ni].Left] = ni;
            _parent[_nodes[ni].Right] = ni;
            return ni;
        }

        /// <summary>线段 vs 轴对齐盒（玩家包围盒按 Minkowski 保守扩张）。</summary>
        private static bool SegmentHitsBox(PmVec s, PmVec d, PmVec mn, PmVec mx, float ex, float ey, float ez)
        {
            float tmin = 0f, tmax = 1f;
            float lo, hi, sv, dv, t1, t2, tmp;
            for (int axis = 0; axis < 3; axis++)
            {
                sv = axis == 0 ? s.X : (axis == 1 ? s.Y : s.Z);
                dv = axis == 0 ? d.X : (axis == 1 ? d.Y : d.Z);
                lo = (axis == 0 ? mn.X : (axis == 1 ? mn.Y : mn.Z)) - (axis == 0 ? ex : (axis == 1 ? ey : ez));
                hi = (axis == 0 ? mx.X : (axis == 1 ? mx.Y : mx.Z)) + (axis == 0 ? ex : (axis == 1 ? ey : ez));
                if (Math.Abs(dv) < 1e-9f)
                {
                    if (sv < lo || sv > hi) return false;
                    continue;
                }
                t1 = (lo - sv) / dv;
                t2 = (hi - sv) / dv;
                if (t1 > t2) { tmp = t1; t1 = t2; t2 = tmp; }
                if (t1 > tmin) tmin = t1;
                if (t2 < tmax) tmax = t2;
                if (tmin > tmax) return false;
            }
            return true;
        }

        /// <summary>把这次 trace 需要逐个测的 brush 收集到 _visit。</summary>
        private void CollectCandidates(PmVec start, PmVec end, PmVec mins, PmVec maxs)
        {
            _visit.Clear();
            _nodeVisits = 0;
            LastTraceNodeVisits = 0;

            if (DisableTree || _nodeCount == 0)
            {
                for (int i = 0; i < Brushes.Count; i++) _visit.Add(i);
                return;
            }

            float ex = Math.Max(Math.Abs(mins.X), Math.Abs(maxs.X));
            float ey = Math.Max(Math.Abs(mins.Y), Math.Abs(maxs.Y));
            float ez = Math.Max(Math.Abs(mins.Z), Math.Abs(maxs.Z));
            PmVec d = end - start;

            int sp = 0;
            _stack[sp++] = 0;
            while (sp > 0)
            {
                int ni = _stack[--sp];
                _nodeVisits++;
                CNode nd = _nodes[ni];
                if (!SegmentHitsBox(start, d, nd.Min, nd.Max, ex, ey, ez)) continue;

                if (nd.Left < 0)
                {
                    for (int k = 0; k < nd.Count; k++) _visit.Add(_order[nd.First + k]);
                }
                else
                {
                    if (sp + 2 > _stack.Length) { AddAllBrushes(); return; }
                    _stack[sp++] = nd.Left;
                    _stack[sp++] = nd.Right;
                }
            }
            LastTraceNodeVisits = _nodeVisits;
        }

        private void AddAllBrushes()
        {
            _visit.Clear();
            for (int i = 0; i < Brushes.Count; i++) _visit.Add(i);
        }

        // ------------------------------------------------ 加载

        public static ClipmapPmoveWorld Load(string path)
        {
            return LoadFromText(File.ReadAllText(path), path);
        }

        public static ClipmapPmoveWorld LoadFromText(string text, string source)
        {
            object rootObj = MiniJson.Parse(text);
            Dictionary<string, object> root = rootObj as Dictionary<string, object>;
            if (root == null) throw new FormatException("clipmap json root is not an object");

            List<object> planes = GetList(root, "planes");
            List<object> sides = GetList(root, "sides");
            List<object> brushes = GetList(root, "brushes");
            List<object> models = GetList(root, "script_brushmodels");
            if (planes == null || brushes == null) throw new FormatException("clipmap json missing planes/brushes");

            // 平面
            List<ClipPlane> plist = new List<ClipPlane>();
            for (int i = 0; i < planes.Count; i++)
            {
                Dictionary<string, object> p = planes[i] as Dictionary<string, object>;
                if (p == null) { plist.Add(new ClipPlane()); continue; }
                ClipPlane cp;
                cp.N = Vec(p, "normal") ?? PmVec.Zero;
                object d;
                cp.D = (p.TryGetValue("dist", out d) ? (float)MiniJson.ToDouble(d) : 0f);
                plist.Add(cp);
            }

            // brushmodel origin（model 号 → brush 下标）
            Dictionary<int, PmVec> brushOrigin = new Dictionary<int, PmVec>();
            Dictionary<int, string> brushName = new Dictionary<int, string>();
            if (models != null)
            {
                for (int i = 0; i < models.Count; i++)
                {
                    Dictionary<string, object> m = models[i] as Dictionary<string, object>;
                    if (m == null) continue;
                    object bi;
                    if (!m.TryGetValue("brush_index", out bi)) continue;
                    int idx = (int)MiniJson.ToDouble(bi);
                    PmVec o = Vec(m, "origin") ?? PmVec.Zero;
                    brushOrigin[idx] = o;
                    object tn;
                    if (m.TryGetValue("targetname", out tn) && tn is string) brushName[idx] = (string)tn;
                }
            }

            ClipmapPmoveWorld w = new ClipmapPmoveWorld();
            w.Source = source ?? "(text)";

            for (int i = 0; i < brushes.Count; i++)
            {
                Dictionary<string, object> b = brushes[i] as Dictionary<string, object>;
                if (b == null) continue;
                ClipBrush cb = new ClipBrush();
                cb.Index = i;
                object v;
                cb.Contents = (b.TryGetValue("contents", out v) ? (int)MiniJson.ToDouble(v) : ClipContents.Solid);
                PmVec origin;
                if (brushOrigin.TryGetValue(i, out origin)) cb.Origin = origin;
                string nm;
                if (brushName.TryGetValue(i, out nm)) cb.Name = nm;

                Dictionary<string, object> bounds = null;
                if (b.TryGetValue("bounds", out v)) bounds = v as Dictionary<string, object>;
                if (bounds != null)
                {
                    cb.BoundsMid = Vec(bounds, "mid") ?? PmVec.Zero;
                    cb.BoundsHalf = Vec(bounds, "half") ?? PmVec.Zero;
                }

                int first = -1, count = 0;
                if (b.TryGetValue("side_first", out v) && v != null && !(v is string))
                    first = (int)MiniJson.ToDouble(v);
                if (b.TryGetValue("numsides", out v) && v != null)
                    count = (int)MiniJson.ToDouble(v);

                cb.Planes = new List<ClipPlane>();
                if (first >= 0 && count > 0 && sides != null)
                {
                    for (int k = 0; k < count; k++)
                    {
                        int si = first + k;
                        if (si < 0 || si >= sides.Count) break;
                        Dictionary<string, object> s = sides[si] as Dictionary<string, object>;
                        if (s == null) continue;
                        object pi;
                        if (!s.TryGetValue("plane", out pi)) continue;
                        int pidx = (int)MiniJson.ToDouble(pi);
                        if (pidx < 0 || pidx >= plist.Count) continue;
                        cb.Planes.Add(plist[pidx]);
                    }
                }

                if (cb.Planes.Count >= 1)
                {
                    // 引擎里 brush 的"缺面"由轴向面/邻接面补齐；这份 clipmap 没有那些数据。
                    // 只补"缺的那个轴"的封口面（不补已有的轴），这样 4 面斜棱柱仍然是精确的斜墙，
                    // 而不会退化成 AABB。
                    AddClosurePlanes(cb);
                    w.PlaneBrushCount++;
                }
                else { cb.Planes.Clear(); w.BoxBrushCount++; }
                w.Brushes.Add(cb);
            }
            object terrainObj;
            if (root.TryGetValue("terrain", out terrainObj))
                w.ParseTerrain(terrainObj as Dictionary<string, object>);
            return w;
        }

        private void ParseTerrain(Dictionary<string, object> t)
        {
            if (t == null) return;
            List<object> verts = GetList(t, "verts");
            List<object> tris = GetList(t, "triIndices");
            if (verts == null || tris == null || verts.Count < 9 || tris.Count < 3) return;
            if (verts.Count % 3 != 0 || tris.Count % 3 != 0) return;

            TerrainMesh m = new TerrainMesh();
            int nv = verts.Count / 3;
            m.V = new PmVec[nv];
            for (int i = 0; i < nv; i++)
            {
                m.V[i] = new PmVec((float)MiniJson.ToDouble(verts[i * 3]),
                                   (float)MiniJson.ToDouble(verts[i * 3 + 1]),
                                   (float)MiniJson.ToDouble(verts[i * 3 + 2]));
            }
            int nt = tris.Count / 3;
            m.T = new int[tris.Count];
            for (int i = 0; i < tris.Count; i++)
            {
                int idx = (int)MiniJson.ToDouble(tris[i]);
                if (idx < 0 || idx >= nv) return;   // fail closed
                m.T[i] = idx;
            }
            m.Order = new int[nt];
            for (int i = 0; i < nt; i++) m.Order[i] = i;
            m.BoundsMin = new PmVec(float.MaxValue, float.MaxValue, float.MaxValue);
            m.BoundsMax = new PmVec(float.MinValue, float.MinValue, float.MinValue);
            for (int i = 0; i < nv; i++)
            {
                m.BoundsMin = new PmVec(Math.Min(m.BoundsMin.X, m.V[i].X),
                                        Math.Min(m.BoundsMin.Y, m.V[i].Y),
                                        Math.Min(m.BoundsMin.Z, m.V[i].Z));
                m.BoundsMax = new PmVec(Math.Max(m.BoundsMax.X, m.V[i].X),
                                        Math.Max(m.BoundsMax.Y, m.V[i].Y),
                                        Math.Max(m.BoundsMax.Z, m.V[i].Z));
            }
            m.Nodes = new TNode[Math.Max(1, nt * 2 + 1)];
            BuildTriTree(m, 0, nt);
            m.NodeCount = _triNodeCount;
            Terrain = m;
        }

        private int _triNodeCount;

        private int NewTNode(TerrainMesh m)
        {
            if (_triNodeCount >= m.Nodes.Length)
                Array.Resize(ref m.Nodes, m.Nodes.Length * 2 + 8);
            TNode n = new TNode();
            n.Left = -1; n.Right = -1;
            m.Nodes[_triNodeCount] = n;
            return _triNodeCount++;
        }

        private int BuildTriTree(TerrainMesh m, int first, int count)
        {
            int ni = NewTNode(m);
            TNode node = m.Nodes[ni];
            node.First = first; node.Count = count;
            PmVec mn = new PmVec(float.MaxValue, float.MaxValue, float.MaxValue);
            PmVec mx = new PmVec(float.MinValue, float.MinValue, float.MinValue);
            for (int k = 0; k < count; k++)
            {
                int tri = m.Order[first + k];
                for (int e = 0; e < 3; e++)
                {
                    PmVec v = m.V[m.T[tri * 3 + e]];
                    mn = new PmVec(Math.Min(mn.X, v.X), Math.Min(mn.Y, v.Y), Math.Min(mn.Z, v.Z));
                    mx = new PmVec(Math.Max(mx.X, v.X), Math.Max(mx.Y, v.Y), Math.Max(mx.Z, v.Z));
                }
            }
            node.Min = mn; node.Max = mx;
            if (count <= 4)
            {
                node.Left = node.Right = -1;
                return ni;
            }
            // 按最长轴排序后对半分
            PmVec ext = mx - mn;
            int axis = ext.X >= ext.Y && ext.X >= ext.Z ? 0 : (ext.Y >= ext.Z ? 1 : 2);
            Array.Sort(m.Order, first, count, new TriAxisComparer(m, axis));
            int half = count / 2;
            node.Left = BuildTriTree(m, first, half);
            node.Right = BuildTriTree(m, first + half, count - half);
            return ni;
        }

        private sealed class TriAxisComparer : IComparer<int>
        {
            private readonly TerrainMesh _m;
            private readonly int _axis;
            public TriAxisComparer(TerrainMesh m, int axis) { _m = m; _axis = axis; }
            public int Compare(int a, int b)
            {
                float ca = Centroid(_m, a, _axis), cb = Centroid(_m, b, _axis);
                return ca < cb ? -1 : (ca > cb ? 1 : 0);
            }
            private static float Centroid(TerrainMesh m, int tri, int axis)
            {
                PmVec a = m.V[m.T[tri * 3]], b = m.V[m.T[tri * 3 + 1]], c = m.V[m.T[tri * 3 + 2]];
                float v = a.X + b.X + c.X;
                if (axis == 1) v = a.Y + b.Y + c.Y;
                else if (axis == 2) v = a.Z + b.Z + c.Z;
                return v;
            }
        }

        public void AddPrism(PmVec mid, PmVec half, int sides, float radius, int contents = ClipContents.PlayerSolid)
        {
            // 便捷构造：axis-aligned 棱柱（用于自测 / 没有 side 表的场景）
            ClipBrush b = new ClipBrush();
            b.Index = Brushes.Count;
            b.Contents = contents;
            b.BoundsMid = mid;
            b.BoundsHalf = half;
            b.Planes = new List<ClipPlane>();
            b.Planes.Add(new ClipPlane { N = new PmVec(1f, 0f, 0f), D = mid.X + half.X });
            b.Planes.Add(new ClipPlane { N = new PmVec(-1f, 0f, 0f), D = -(mid.X - half.X) });
            b.Planes.Add(new ClipPlane { N = new PmVec(0f, 1f, 0f), D = mid.Y + half.Y });
            b.Planes.Add(new ClipPlane { N = new PmVec(0f, -1f, 0f), D = -(mid.Y - half.Y) });
            AddClosurePlanes(b);
            PlaneBrushCount++;
            Brushes.Add(b);
            _treeDirty = true;
        }

        /// <summary>
        /// 给 brush 补"封口面"。
        /// brush 的序列化 side 表可能只列出非轴向面（引擎的轴向面由 bounds 隐含），
        /// 少于 6 面时平面交集是无限/开放区域。AABB 是 brush 的保守包围，
        /// 与它求交不会切掉 brush 本体，所以**统一补 AABB 六面**：
        ///  · ≥4 面的闭合棱柱：AABB 面落在本体外侧，等价于 no-op；
        ///  · 1–3 面的开放形状：把无限半空间收进真实包围盒。
        /// </summary>
        private static void AddClosurePlanes(ClipBrush b)
        {
            float hx = b.BoundsHalf.X, hy = b.BoundsHalf.Y, hz = b.BoundsHalf.Z;
            float cx = b.BoundsMid.X, cy = b.BoundsMid.Y, cz = b.BoundsMid.Z;
            if (hx <= 0f || hy <= 0f || hz <= 0f) return;
            b.Planes.Add(new ClipPlane { N = new PmVec(1f, 0f, 0f), D = cx + hx });
            b.Planes.Add(new ClipPlane { N = new PmVec(-1f, 0f, 0f), D = -(cx - hx) });
            b.Planes.Add(new ClipPlane { N = new PmVec(0f, 1f, 0f), D = cy + hy });
            b.Planes.Add(new ClipPlane { N = new PmVec(0f, -1f, 0f), D = -(cy - hy) });
            b.Planes.Add(new ClipPlane { N = new PmVec(0f, 0f, 1f), D = cz + hz });
            b.Planes.Add(new ClipPlane { N = new PmVec(0f, 0f, -1f), D = -(cz - hz) });
        }

        public void AddBox(PmVec mid, PmVec half, int contents = ClipContents.PlayerSolid)
        {
            ClipBrush b = new ClipBrush();
            b.Index = Brushes.Count;
            b.Contents = contents;
            b.BoundsMid = mid;
            b.BoundsHalf = half;
            b.Planes = new List<ClipPlane>();
            BoxBrushCount++;
            Brushes.Add(b);
            _treeDirty = true;
        }

        private static List<object> GetList(Dictionary<string, object> o, string key)
        {
            object v;
            return o.TryGetValue(key, out v) ? (v as List<object>) : null;
        }

        private static PmVec? Vec(Dictionary<string, object> o, string key)
        {
            object raw;
            if (!o.TryGetValue(key, out raw)) return null;
            List<object> arr = raw as List<object>;
            if (arr == null || arr.Count < 3) return null;
            return new PmVec((float)MiniJson.ToDouble(arr[0]),
                             (float)MiniJson.ToDouble(arr[1]),
                             (float)MiniJson.ToDouble(arr[2]));
        }

        // ------------------------------------------------ 碰撞

        public bool Trace(PmVec start, PmVec end, PmVec mins, PmVec maxs, out PmTrace result)
        {
            return TraceMasked(start, end, mins, maxs, ContentsMask, out result);
        }

        /// <summary>
        /// [RE] 子弹/视线用的 trace：mask 取客户端子弹调用点的实测值 0x02806001（ClipContents.Bullet）。
        /// 注意它**不含 PLAYERCLIP**：clip_player 挡玩家但不挡子弹；cqb_gate_clip 反之。
        /// </summary>
        public bool TraceShot(PmVec start, PmVec end, PmVec mins, PmVec maxs, out PmTrace result)
        {
            return TraceMasked(start, end, mins, maxs, ClipContents.Bullet, out result);
        }

        private bool TraceTerrain(PmVec start, PmVec end, PmVec mins, PmVec maxs,
                                  out float frac, out PmVec normal, out bool startSolid)
        {
            frac = 1f; normal = PmVec.Zero; startSolid = false;
            TerrainMesh m = Terrain;
            if (m == null || m.Nodes == null || m.NodeCount == 0) return false;

            PmVec delta = end - start;
            float ex = Math.Max(Math.Abs(mins.X), Math.Abs(maxs.X));
            float ey = Math.Max(Math.Abs(mins.Y), Math.Abs(maxs.Y));
            float ez = Math.Max(Math.Abs(mins.Z), Math.Abs(maxs.Z));
            float best = 1f;
            PmVec bestN = PmVec.Zero;
            bool hit = false;
            QueryTri(m, 0, start, delta, mins, maxs, ex, ey, ez, ref best, ref bestN, ref hit);
            if (!hit) return false;
            frac = best; normal = bestN;
            return true;
        }

        private static void QueryTri(TerrainMesh m, int ni, PmVec start, PmVec delta,
                                     PmVec mins, PmVec maxs, float ex, float ey, float ez,
                                     ref float best, ref PmVec bestN, ref bool hit)
        {
            if (ni < 0 || ni >= m.NodeCount) return;
            TNode n = m.Nodes[ni];
            if (!SegmentHitsBox(start, delta, n.Min, n.Max, ex, ey, ez)) return;
            if (n.Left < 0 || n.Right < 0)
            {
                for (int k = 0; k < n.Count; k++)
                {
                    int tri = m.Order[n.First + k];
                    float tf; PmVec tn;
                    if (TestTri(m, tri, start, delta, mins, maxs, out tf, out tn))
                    {
                        if (tf < best) { best = tf; bestN = tn; hit = true; }
                    }
                }
                return;
            }
            QueryTri(m, n.Left, start, delta, mins, maxs, ex, ey, ez, ref best, ref bestN, ref hit);
            QueryTri(m, n.Right, start, delta, mins, maxs, ex, ey, ez, ref best, ref bestN, ref hit);
        }

        private static bool TestTri(TerrainMesh m, int tri, PmVec start, PmVec delta,
                                    PmVec mins, PmVec maxs, out float frac, out PmVec normal)
        {
            frac = 1f; normal = PmVec.Zero;
            PmVec a = m.V[m.T[tri * 3]], b = m.V[m.T[tri * 3 + 1]], c = m.V[m.T[tri * 3 + 2]];
            PmVec nrm = PmVec.Cross(b - a, c - a);
            if (PmVec.Normalize(ref nrm) < 1e-6f) return false;

            float expand =
                -(nrm.X >= 0f ? nrm.X * mins.X : nrm.X * maxs.X)
                -(nrm.Y >= 0f ? nrm.Y * mins.Y : nrm.Y * maxs.Y)
                -(nrm.Z >= 0f ? nrm.Z * mins.Z : nrm.Z * maxs.Z);
            float d = PmVec.Dot(nrm, a) + expand;
            float sd = PmVec.Dot(nrm, start) - d;
            float den = PmVec.Dot(nrm, delta);
            if (Math.Abs(den) < 1e-9f) return false;
            float t = -sd / den;
            if (t < 0f || t > 1f) return false;

            PmVec p = start + delta * t;
            if (!PointInTri(p, a, b, c, nrm)) return false;

            PmVec hitN = nrm;
            if (PmVec.Dot(hitN, delta) > 0f) hitN = hitN * -1f;
            frac = t; normal = hitN;
            return true;
        }

        private static bool PointInTri(PmVec p, PmVec a, PmVec b, PmVec c, PmVec n)
        {
            // 投影到法线主轴，用重心坐标判内。
            float ax = Math.Abs(n.X), ay = Math.Abs(n.Y), az = Math.Abs(n.Z);
            float u, v;
            if (ax >= ay && ax >= az)
            { u = p.Y; v = p.Z; }
            else if (ay >= az)
            { u = p.X; v = p.Z; }
            else
            { u = p.X; v = p.Y; }
            float au, av, bu, bv, cu, cv;
            if (ax >= ay && ax >= az)
            { au = a.Y; av = a.Z; bu = b.Y; bv = b.Z; cu = c.Y; cv = c.Z; }
            else if (ay >= az)
            { au = a.X; av = a.Z; bu = b.X; bv = b.Z; cu = c.X; cv = c.Z; }
            else
            { au = a.X; av = a.Y; bu = b.X; bv = b.Y; cu = c.X; cv = c.Y; }

            float v0u = bu - au, v0v = bv - av;
            float v1u = cu - au, v1v = cv - av;
            float v2u = u - au, v2v = v - av;
            float den = v0u * v1v - v1u * v0v;
            if (Math.Abs(den) < 1e-9f) return false;
            float r = (v2u * v1v - v1u * v2v) / den;
            float s = (v0u * v2v - v2u * v0v) / den;
            const float eps = -1e-3f;
            return r >= eps && s >= eps && r + s <= 1f - eps;
        }

        /// <summary>用任意 contents mask 做 trace（诊断/自测用）。</summary>
        public bool TraceMasked(PmVec start, PmVec end, PmVec mins, PmVec maxs, int contentsMask, out PmTrace result)
        {
            result = new PmTrace();
            result.Fraction = 1f;
            result.Normal = PmVec.Zero;
            result.EntityNum = 0x7FF;

            PmVec delta = end - start;
            float best = 1f;
            PmVec bestN = PmVec.Zero;
            int bestEntity = 0x7FF;
            bool hit = false;

            // ---- 地面兜底 ----
            if (HasGround)
            {
                float startBottom = start.Z + mins.Z;
                if (startBottom < GroundZ - 0.001f)
                {
                    // 起点已经陷进地面：交给上层处理（清零速度）
                    result.StartSolid = true; result.AllSolid = true; result.Fraction = 0f;
                    return true;
                }
                float endBottom = end.Z + mins.Z;
                if (endBottom < GroundZ && delta.Z < 0f)
                {
                    float t = (GroundZ - startBottom) / (endBottom - startBottom);
                    if (t < 0f) t = 0f;
                    if (t > 1f) t = 1f;
                    if (t < best) { best = t; bestN = new PmVec(0f, 0f, 1f); bestEntity = 0; hit = true; }
                }
            }

            // ---- terrain 三角形（type-15，wave3） ----
            if (Terrain != null)
            {
                float tf;
                PmVec tn;
                bool tstart;
                if (TraceTerrain(start, end, mins, maxs, out tf, out tn, out tstart))
                {
                    if (tstart)
                    {
                        result.StartSolid = true; result.AllSolid = true; result.Fraction = 0f;
                        return true;
                    }
                    if (tf < best) { best = tf; bestN = tn; bestEntity = 0; hit = true; }
                }
            }

            // 玩家盒的 Minkowski 扩张在逐平面处计算（见下），这里不再预取半长。

            if (_treeDirty) BuildTree();
            CollectCandidates(start, end, mins, maxs);
            LastTraceBrushVisits = _visit.Count;
            LastTraceContentsSkips = 0;

            for (int qi = 0; qi < _visit.Count; qi++)
            {
                int i = _visit[qi];
                ClipBrush b = Brushes[i];

                if (!b.Enabled) continue;
                // contents 过滤：不挡此类 trace 的 brush（水/仅玩家 clip 等）直接跳过。
                if (!ClipContents.Blocks(b.Contents, contentsMask))
                {
                    LastTraceContentsSkips++;
                    continue;
                }

                if (b.Planes.Count > 0)
                {
                    // ---- 凸体：按平面裁剪的扫掠 ----
                    float enter = float.NegativeInfinity, leave = float.PositiveInfinity;
                    PmVec enterN = PmVec.Zero;
                    bool miss = false;
                    bool startInside = true;

                    for (int k = 0; k < b.Planes.Count; k++)
                    {
                        PmVec n = b.Planes[k].N;
                        // brushmodel 平移 + AABB 支撑扩张。
                        // 扩张量 = -min_{corner}(n·corner)：
                        //   n 分量为正 → 用 mins（盒子朝负方向的那一侧），为负 → 用 maxs。
                        // 玩家 box 的 z 是 0..72（不对称），不能用 max(|min|,|max|) 统一加 72，
                        // 否则地板/天花板平面会各向多扩 72，出生点会被误判 StartSolid。
                        float expand =
                            -(n.X >= 0f ? n.X * mins.X : n.X * maxs.X)
                            -(n.Y >= 0f ? n.Y * mins.Y : n.Y * maxs.Y)
                            -(n.Z >= 0f ? n.Z * mins.Z : n.Z * maxs.Z);
                        float d = b.Planes[k].D + PmVec.Dot(n, b.Origin) + expand;
                        float sd = PmVec.Dot(n, start) - d;
                        if (sd > -1e-3f) startInside = false;   // 只有严格在内部才算 StartSolid（贴面不算）
                        float den = PmVec.Dot(n, delta);
                        if (Math.Abs(den) < 1e-9f)
                        {
                            if (sd > 1e-3f) { miss = true; break; }
                            continue;
                        }
                        float t = -sd / den;
                        if (den < 0f)
                        {
                            if (t > enter) { enter = t; enterN = n; }
                        }
                        else
                        {
                            if (t < leave) leave = t;
                        }
                        if (enter > leave) { miss = true; break; }
                    }

                    if (miss) continue;
                    if (startInside)
                    {
                        result.StartSolid = true; result.AllSolid = true; result.Fraction = 0f;
                        result.EntityNum = i;
                        return true;
                    }
                    // enter < 0 表示起点已经在入口平面之后（含正好贴面）：这不是"从外面撞进来"，
                    // 交给"贴面滑行"逻辑（denom 处理）而不是在这里报 t=0 的假命中。
                    if (enter < -1e-4f) continue;
                    if (enter < 0f) enter = 0f;
                    if (enter > 1f || enter >= best || enter > leave) continue;
                    best = enter; bestN = enterN; bestEntity = i; hit = true;
                }
                else
                {
                    // ---- 盒子 fallback（精确 AABB）----
                    PmVec mid, half;
                    if (b.Origin.X != 0f || b.Origin.Y != 0f || b.Origin.Z != 0f)
                    {
                        mid = b.BoundsMid + b.Origin; half = b.BoundsHalf;
                    }
                    else { mid = b.BoundsMid; half = b.BoundsHalf; }
                    if (half.X <= 0f || half.Y <= 0f || half.Z <= 0f) continue;

                    float eminx = mid.X - half.X - maxs.X, emaxx = mid.X + half.X - mins.X;
                    float eminy = mid.Y - half.Y - maxs.Y, emaxy = mid.Y + half.Y - mins.Y;
                    float eminz = mid.Z - half.Z - maxs.Z, emaxz = mid.Z + half.Z - mins.Z;

                    if (start.X > eminx && start.X < emaxx && start.Y > eminy && start.Y < emaxy &&
                        start.Z > eminz && start.Z < emaxz)
                    {
                        result.StartSolid = true; result.AllSolid = true; result.Fraction = 0f;
                        result.EntityNum = i;
                        return true;
                    }

                    float tNear = float.NegativeInfinity, tFar = float.PositiveInfinity;
                    int nearAxis = -1; float nearSign = 0f;
                    bool bmiss = false;
                    for (int axis = 0; axis < 3; axis++)
                    {
                        float s = axis == 0 ? start.X : (axis == 1 ? start.Y : start.Z);
                        float dv = axis == 0 ? delta.X : (axis == 1 ? delta.Y : delta.Z);
                        float lo = axis == 0 ? eminx : (axis == 1 ? eminy : eminz);
                        float hi = axis == 0 ? emaxx : (axis == 1 ? emaxy : emaxz);
                        if (Math.Abs(dv) < 1e-9f)
                        {
                            if (s <= lo || s >= hi) { bmiss = true; break; }
                            continue;
                        }
                        float t1 = (lo - s) / dv, t2 = (hi - s) / dv;
                        float sgn = -1f;
                        if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; sgn = 1f; }
                        if (t1 > tNear) { tNear = t1; nearAxis = axis; nearSign = sgn; }
                        if (t2 < tFar) tFar = t2;
                        if (tNear > tFar) { bmiss = true; break; }
                    }
                    if (bmiss || nearAxis < 0 || tFar < 0f) continue;
                    if (tNear < -1e-4f) continue;                  // 起点已在盒内（且非严格内部）：不算撞入
                    float frac = tNear < 0f ? 0f : tNear;
                    if (frac > 1f || frac >= best) continue;
                    best = frac;
                    bestN = nearAxis == 0 ? new PmVec(nearSign, 0f, 0f)
                          : nearAxis == 1 ? new PmVec(0f, nearSign, 0f)
                          : new PmVec(0f, 0f, nearSign);
                    bestEntity = i;
                    hit = true;
                }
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

        /// <summary>
        /// 点内容（CM_PointContents 语义）：返回该点所在所有 brush 的 contents 的并集。
        /// contentsMask 非 0 时只统计与 mask 相交的 brush（引擎的 G_PointContents 就是带 mask 的）。
        /// </summary>
        public int PointContents(PmVec p, int contentsMask = 0)
        {
            int acc = 0;
            for (int i = 0; i < Brushes.Count; i++)
            {
                ClipBrush b = Brushes[i];
                if (!b.Enabled) continue;
                if (contentsMask != 0 && !ClipContents.Blocks(b.Contents, contentsMask)) continue;
                if (ContainsPoint(b, p)) acc |= b.Contents;
            }
            return acc;
        }

        /// <summary>点是否在 brush 内：有平面用平面（与扫掠同口径），否则用以其中心为原点的 AABB。</summary>
        public static bool ContainsPoint(ClipBrush b, PmVec p)
        {
            if (b.Planes != null && b.Planes.Count > 0)
            {
                // 平面存的是 brush 模型空间（与 Trace 一样只加 brushmodel origin）
                PmVec q = p - b.Origin;
                for (int k = 0; k < b.Planes.Count; k++)
                {
                    ClipPlane pl = b.Planes[k];
                    if (PmVec.Dot(pl.N, q) - pl.D > 1e-3f) return false;
                }
                return true;
            }
            PmVec qb = p - (b.BoundsMid + b.Origin);
            PmVec h = b.BoundsHalf;
            if (h.X <= 0f || h.Y <= 0f || h.Z <= 0f) return false;
            return Math.Abs(qb.X) <= h.X && Math.Abs(qb.Y) <= h.Y && Math.Abs(qb.Z) <= h.Z;
        }
    }
}
