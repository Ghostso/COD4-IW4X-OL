// CODOL Combat Server v0.1 -- 武器定义表（服务端权威数值）
//
// 真实 weaponDef 数值在 .ff/运行时 zone 里（本轮只静态解出字段语义：射速 +0xE70、换弹 +0x85C..、
// 抬枪 +0x89C 等，见 RE_319_COPY_20261115/analysis/weapon_timing_fields.md）。
// 在拿到完整 weaponDef 表之前，用配置 JSON 覆盖；内置表只覆盖参考实现已验证的几把武器。
//
// JSON 形态（整文件或 LoadFromText）：
// { "weapons": [ {"id":1156,"name":"...","damage":30,"fire_ms":71,"capacity":30,"reserve":90,
//                "ads_per_sec":4,"semi":false,"reload_ms":2029,"empty_reload_ms":2799,
//                "reload_add_ms":1399,"empty_reload_add_ms":1399,
//                "alt_weapon":0,"pellets":1,"spread_deg":0,"range":8192,
//                "falloff_start":1500,"falloff_end":8192,"falloff_min":0.5,"headshot_mult":1.5} ],
//   "backpack1":[1156], "backpack2":[1157,1158,317] }
using System;
using System.Collections.Generic;
using System.IO;

namespace Codol.Combat.Engine
{
    public sealed class WeaponDef
    {
        public int Id;
        /// <summary>
        /// zone 内部的 weaponDef 资源序号（121..8508）。
        /// ⚠ **不是**客户端武器表索引 —— 客户端表（0x1988B50，1136 项）是按当前
        /// zone 实际装载的 weaponDef 压缩出的紧凑索引，两者不同空间。
        /// </summary>
        public int AssetIndex = 0;
        public string Name = "";
        public int Damage = 30;
        public int AmmoKey = 0;
        /// <summary>[RE] weaponDef+0x7F4：解析后的 ammoIndex（ps+0x494 的键）；离线资产为 0。</summary>
        public int AmmoIndex = 0;
        /// <summary>[RE] weaponDef+0x7EC：baseWeaponIndex（ps+0x41C 的键）；离线资产为 0。</summary>
        public int BaseWeaponIndex = 0;
        public int FireMs = 100;
        public int Capacity = 30;
        public int Reserve = 90;
        public double AdsPerSec = 4.0;
        // [RE] weaponDef+0xD08/+0xD0C：ADS 每毫秒速率（0.00125..0.1111）。
        public double AdsRateInPerMs = 0.0;
        public double AdsRateOutPerMs = 0.0;
        public bool Semi = false;
        public int ReloadMs = 2000, EmptyReloadMs = 2600, ReloadAddMs = 1400, EmptyReloadAddMs = 1400;

        // [RE] weaponDef +0x908/+0x90C：地面愿望速度乘子（fA / fB，见 WISHSPEED_CLOSURE §2）。
        // fA 在非 slowGate 时逐帧乘 ws；fB>0 时也逐帧乘。没有数据时用中性 1.0。
        public double MoveScaleA = 1.0;
        public double MoveScaleB = 1.0;
        // [RE] weaponDef +0x92C：瞄准类别（0/2/3；0=非瞄准武器）；+0x58C 武器类、+0x598 开火类。
        public int WeaponAimClass = 0;
        public int WeaponClass = 0;
        public int FireType = 0;
        // [RE] weaponDef +0x950..+0x97C：12 个视角高度/仰角用 float（0x423060 及 0x426AB0 的输入）。
        // 默认值是常见步枪一档（ak47/g36c）；真实表由 ff_weapon_view.py 输出后覆盖。
        public double[] View = new double[] { 5, 3.5, 2, 6, 6, 6, 4, 0.6, 0, 5, 1.05, 1.1 };
        // [RE] weaponDef+0x910：姿态过渡时长乘子（0x412EB6）。
        public double StanceTimeMul = 1.0;

        // 变形武器：alt_weapon = 变形后的武器 id（0 = 不可变形）
        public int AltWeapon = 0;
        public int TransformMs = 400;          // [HYP] 抬枪/变形时长，默认取 +0x89C 众数 400ms

        // 弹道
        public int Pellets = 1;
        public double SpreadDeg = 0.0;
        public double SpreadAdsDeg = 0.0;
        /// <summary>[RE] weaponDef+0x80C：burst 发数（0/1 = 非 burst）。</summary>
        public int BurstCount = 1;
        /// <summary>[RE] weaponDef+0x89C：抬枪/切枪时间（ms）。</summary>
        public int RaiseMs = 0;
        public double Range = 8192.0;
        public double FalloffStart = 1500.0;
        public double FalloffEnd = 8192.0;
        public double FalloffMin = 0.5;
        public double HeadshotMultiplier = 1.5;
        // [RE] weaponDef +0xD14/D18/D24 端点、+0xD28..0xD3C 距离、+0xA30/A34 缩放、+0xD4C 18 倍率
        // （DAMAGE_SOURCE.md；服务端当前仍用线性衰减，字段先入表备接线）。
        public int DamageEnd1, DamageEnd2, DamageEnd3;
        /// <summary>[RE] 6 端点伤害：d10,d14,d18,d1c,d20,d24（与 DamageRanges 一一配对）。</summary>
        public int[] DamageEndpoints = new int[6];
        /// <summary>[RE] 0xFE4 备用伤害；默认不用。</summary>
        public int DamageAlt;
        public double[] DamageRanges = new double[6];
        public double[] DamageScales = new double[2];
        public double[] HitMultipliers = new double[18];
    }

    public sealed class WeaponRegistry
    {
        public readonly Dictionary<int, WeaponDef> ById = new Dictionary<int, WeaponDef>();
        public readonly List<int> Backpack1 = new List<int>();
        public readonly List<int> Backpack2 = new List<int>();
        /// <summary>开局使用哪个背包（1/2）；由 cfg 的 player_backpack 覆盖。</summary>
        public int DefaultBackpack = 1;
        public string Source = "(built-in)";

        /// <summary>用 cfg 的 weapon_backpack1/2 覆盖内置背包（null = 保持原样）。</summary>
        public void OverrideBackpacks(int[] b1, int[] b2)
        {
            if (b1 != null && b1.Length > 0)
            {
                Backpack1.Clear();
                foreach (int id in b1) if (id > 0) Backpack1.Add(id);
            }
            if (b2 != null && b2.Length > 0)
            {
                Backpack2.Clear();
                foreach (int id in b2) if (id > 0) Backpack2.Add(id);
            }
        }

        /// <summary>
        /// 客户端武器表索引上界（不含）。
        /// 客户端 0x00423AE0: `mov eax,[0x827F738]; inc eax; cmp ecx,eax; jae 0x423C6A`
        /// —— 索引 >= 该值会被静默丢弃。
        /// ⚠ 该上界**随已加载 zone 变化**（转储实测 1135，但那是断开后的状态），
        /// 不能当成常量写死。默认 int.MaxValue = 不夹取；需要时用 config 收紧。
        /// </summary>
        public int ClientTableLimit = int.MaxValue;

        /// <summary>索引是否落在客户端武器表内。</summary>
        public bool IsClientIndexValid(int id) { return id >= 0 && id < ClientTableLimit; }

        /// <summary>把越界索引夹回表内（优先用已有定义，否则取第一个有效 id）。</summary>
        public int ClampToClientTable(int id)
        {
            if (IsClientIndexValid(id)) return id;
            foreach (int k in ById.Keys)
                if (IsClientIndexValid(k)) return k;
            return id;   // 找不到就不动，避免静默改成 0
        }

        public static WeaponRegistry BuiltIn()
        {
            WeaponRegistry r = new WeaponRegistry();
            // id 沿用参考实现 battle_server.py 的 1156/1157/1158（该实现配合真客户端
            // 跑出过可玩正样本，ack 0→10586、269 条 usercmd），不要改。
            // 客户端武器表长度随已加载 zone 变化；若某次运行表更短，
            // 由 SanitizeBackpacks() 按 ClientTableLimit 兜底（默认不夹取）。
            r.Add(new WeaponDef { Id = 1156, AmmoKey = 585, Name = "ref-rifle", Damage = 30, FireMs = 71, Capacity = 30, Reserve = 90, AdsPerSec = 4 });
            r.Add(new WeaponDef { Id = 1157, AmmoKey = 1112, Name = "ref-lmg", Damage = 35, FireMs = 59, Capacity = 36, Reserve = 108, AdsPerSec = 5,
                                  ReloadMs = 2000, EmptyReloadMs = 2609, ReloadAddMs = 1299, EmptyReloadAddMs = 1399 });
            r.Add(new WeaponDef { Id = 1158, AmmoKey = 646, Name = "ref-sniper", Damage = 45, FireMs = 90, Capacity = 15, Reserve = 45, AdsPerSec = 8,
                                  Semi = true, ReloadMs = 1799, EmptyReloadMs = 2000, ReloadAddMs = 1350, EmptyReloadAddMs = 1399 });
            r.Add(new WeaponDef { Id = 317, AmmoKey = 317, Name = "ref-empty", Damage = 0, FireMs = 800, Capacity = 0, Reserve = 0, AdsPerSec = 0 });
            r.Backpack1.Add(1156);
            r.Backpack2.Add(1157); r.Backpack2.Add(1158); r.Backpack2.Add(317);
            return r;
        }

        public void Add(WeaponDef d)
        {
            if (d == null || d.Id <= 0) return;
            ById[d.Id] = d;
        }

        /// <summary>未知 id 也返回一个可用的默认定义（不能因为武器表缺项就不让玩家开火）。</summary>
        public WeaponDef Get(int id)
        {
            WeaponDef d;
            if (ById.TryGetValue(id, out d) && d != null) return d;
            d = new WeaponDef();
            d.Id = id;
            d.Name = "unknown-" + id;
            return d;
        }

        public bool Has(int id) { return ById.ContainsKey(id); }

        /// <summary>
        /// 按武器名查当前表里的 id（完全匹配优先，其次子串，忽略大小写）。
        /// 用于大厅 loadout（报告 241 的记录带 item id；按名解析不受重编顺序影响）。
        /// </summary>
        public int FindByName(string name)
        {
            if (string.IsNullOrEmpty(name)) return 0;
            string w = name.Trim().ToLowerInvariant();
            int best = 0;
            foreach (KeyValuePair<int, WeaponDef> kv in ById)
            {
                string n = (kv.Value.Name ?? "").ToLowerInvariant();
                if (n == w) return kv.Key;
                if (best == 0 && n.Length > 0 && n.Contains(w)) best = kv.Key;
            }
            return best;
        }

        public static WeaponRegistry Load(string path)
        {
            return LoadFromText(File.ReadAllText(path), path);
        }

        public static WeaponRegistry LoadFromText(string text, string source)
        {
            object rootObj = MiniJson.Parse(text);
            Dictionary<string, object> root = rootObj as Dictionary<string, object>;
            if (root == null) throw new FormatException("weapon defs json root is not an object");

            WeaponRegistry r = new WeaponRegistry();
            r.Source = source ?? "(text)";
            object v;
            List<object> arr;
            if (root.TryGetValue("weapons", out v) && (arr = v as List<object>) != null)
            {
                foreach (object o in arr)
                {
                    Dictionary<string, object> w = o as Dictionary<string, object>;
                    if (w == null) continue;
                    WeaponDef d = new WeaponDef();
                    // [178 定案 2026-11-18] 客户端武器表（0x1988B50，1136 项）是
                    // **按当前 zone 装载的 weaponDef 压缩出的紧凑索引**，
                    // 与 zone 内部的 asset_index（121..8508）**不是同一个空间**。
                    // 所以不能直接把 asset_index 或 1000000+asset_index 发出去。
                    // 这里保留原始 id 作 key；真正发给客户端的索引由
                    // ClientTableLimit + SanitizeBackpacks 保证落在表内。
                    d.Id = Int(w, "id", 0);
                    d.AssetIndex = Int(w, "asset_index", 0);
                    d.AmmoKey = Int(w, "ammo_key", d.Id);
                    d.AmmoIndex = Int(w, "ammo_index", d.Id);
                    d.BaseWeaponIndex = Int(w, "base_weapon_index", d.AmmoKey);
                    d.Name = Str(w, "name", "");
                    d.Damage = Int(w, "damage", 30);
                    d.DamageAlt = Int(w, "damage_alt", 0);
                    ReadIntArray(w, "damage_endpoints", d.DamageEndpoints);
                    if (d.DamageEndpoints[0] == 0)
                    {
                        // 旧键回退：endpoint_3 是 d24，不是 d1c。
                        d.DamageEndpoints[0] = d.Damage;
                        d.DamageEndpoints[1] = Int(w, "damage_endpoint_1", 0);
                        d.DamageEndpoints[2] = Int(w, "damage_endpoint_2", 0);
                        d.DamageEndpoints[3] = Int(w, "damage_endpoint_4", 0);
                        d.DamageEndpoints[4] = Int(w, "damage_endpoint_5", 0);
                        d.DamageEndpoints[5] = Int(w, "damage_endpoint_3", 0);
                    }
                    d.DamageEnd1 = Int(w, "damage_endpoint_1", 0);
                    d.DamageEnd2 = Int(w, "damage_endpoint_2", 0);
                    d.DamageEnd3 = Int(w, "damage_endpoint_3", 0);
                    ReadNumList(w, "damage_ranges", d.DamageRanges);
                    ReadNumList(w, "damage_scales", d.DamageScales);
                    ReadNumList(w, "hit_multipliers", d.HitMultipliers);
                    d.FireMs = Int(w, "fire_ms", 100);
                    d.Capacity = Int(w, "capacity", 30);
                    d.Reserve = Int(w, "reserve", d.Capacity * 3);
                    d.AdsPerSec = Num(w, "ads_per_sec", 4);
                    d.AdsRateInPerMs = Num(w, "ads_rate_in", 0);
                    d.AdsRateOutPerMs = Num(w, "ads_rate_out", 0);
                    if (d.AdsRateInPerMs > 0) d.AdsPerSec = d.AdsRateInPerMs * 1000.0;
                    d.Semi = BoolVal(w, "semi", false);
                    d.ReloadMs = Int(w, "reload_ms", 2000);
                    d.EmptyReloadMs = Int(w, "empty_reload_ms", 2600);
                    d.ReloadAddMs = Int(w, "reload_add_ms", 1400);
                    d.EmptyReloadAddMs = Int(w, "empty_reload_add_ms", 1400);
                    d.AltWeapon = Int(w, "alt_weapon", 0);
                    d.TransformMs = Int(w, "transform_ms", 400);
                    d.Pellets = Int(w, "pellets", 1);
                    d.SpreadDeg = Num(w, "spread_deg", 0);
                    d.SpreadAdsDeg = Num(w, "spread_ads_deg", d.SpreadDeg);
                    d.BurstCount = Int(w, "burst_count", 1);
                    d.RaiseMs = Int(w, "raise_ms", 0);
                    d.Range = Num(w, "range", 8192);
                    d.FalloffStart = Num(w, "falloff_start", 1500);
                    d.FalloffEnd = Num(w, "falloff_end", 8192);
                    d.FalloffMin = Num(w, "falloff_min", 0.5);
                    d.HeadshotMultiplier = Num(w, "headshot_mult", 1.5);
                    d.MoveScaleA = Num(w, "move_scale_908", 1.0);
                    d.MoveScaleB = Num(w, "move_scale_90C", 1.0);
                    d.StanceTimeMul = Num(w, "stance_time_mul", 1.0);
                    d.WeaponAimClass = Int(w, "weapon_aim_class", 0);
                    d.WeaponClass = Int(w, "weapon_class", 0);
                    d.FireType = Int(w, "fire_type", 0);
                    ReadNumList(w, "view", d.View);
                    r.Add(d);
                }
            }
            ReadIntList(root, "backpack1", r.Backpack1);
            ReadIntList(root, "backpack2", r.Backpack2);
            if (r.Backpack1.Count == 0) r.Backpack1.Add(1156);
            if (r.Backpack2.Count == 0) { r.Backpack2.Add(1157); r.Backpack2.Add(1158); r.Backpack2.Add(317); }
            // 注意：这里**不**夹取。上界随 zone 变化，由调用方在设好
            // ClientTableLimit 后显式调用 SanitizeBackpacks()。
            return r;
        }

        /// <summary>
        /// [178 定案 2026-11-18] 把背包里越界的武器 id 夹回客户端武器表内。
        /// 越界 id 发进快照 idx39 会让客户端静默丢弃该武器，
        /// 随后每帧 Com_Error(178) 并 cancelConnect。
        /// </summary>
        public void SanitizeBackpacks()
        {
            for (int i = 0; i < Backpack1.Count; i++)
                if (!IsClientIndexValid(Backpack1[i])) Backpack1[i] = ClampToClientTable(Backpack1[i]);
            for (int i = 0; i < Backpack2.Count; i++)
                if (!IsClientIndexValid(Backpack2[i])) Backpack2[i] = ClampToClientTable(Backpack2[i]);
        }

        /// <summary>
        /// 把定义表重编成**紧凑索引 1..N**（按 AssetIndex 升序，无 AssetIndex 的按原 Id）。
        ///
        /// 动机：客户端武器表（0x1988B50，1136 项）是按当前 zone 实际装载的
        /// weaponDef 压缩出的紧凑索引，与 zone 内部的 asset_index（121..8508）
        /// 不是同一空间，也与 weapons_codol_reference.json 的 id（1000000+ai）无关。
        /// 直接把这些 id 发进快照必然越界，客户端静默丢弃 -> 无 viewmodel ->
        /// 每帧 Com_Error(178) -> cancelConnect。
        ///
        /// 重编后：Id = 1..N，AssetIndex 保留原值供日志对照。
        /// 同时把背包重置为「前 N 把」，因为原 backpack 列表引用的是旧 id。
        /// </summary>
        /// <param name="preferNames">优先选入背包的武器名（按顺序匹配，忽略大小写，子串匹配）</param>
        /// <returns>重编后的 旧Id -> 新Id 映射</returns>
        public Dictionary<int, int> RenumberCompact(string[] preferNames)
        {
            List<WeaponDef> all = new List<WeaponDef>(ById.Values);
            all.Sort(delegate (WeaponDef a, WeaponDef b)
            {
                int ka = a.AssetIndex > 0 ? a.AssetIndex : a.Id;
                int kb = b.AssetIndex > 0 ? b.AssetIndex : b.Id;
                return ka.CompareTo(kb);
            });

            Dictionary<int, int> map = new Dictionary<int, int>();
            Dictionary<int, WeaponDef> newById = new Dictionary<int, WeaponDef>();
            int next = 1;
            foreach (WeaponDef d in all)
            {
                map[d.Id] = next;
                d.Id = next;
                newById[next] = d;
                next++;
            }

            ById.Clear();
            foreach (KeyValuePair<int, WeaponDef> kv in newById) ById[kv.Key] = kv.Value;

            // 背包重置：优先按名字挑，挑不到就按顺序取前几把
            Backpack1.Clear(); Backpack2.Clear();
            List<int> picked = new List<int>();
            if (preferNames != null)
            {
                foreach (string want in preferNames)
                {
                    if (string.IsNullOrEmpty(want)) continue;
                    string w = want.Trim().ToLowerInvariant();
                    int best = -1;
                    foreach (KeyValuePair<int, WeaponDef> kv in newById)
                    {
                        string n = (kv.Value.Name ?? "").ToLowerInvariant();
                        if (n == w) { best = kv.Key; break; }          // 完全匹配优先
                        if (best < 0 && n.Contains(w)) best = kv.Key;   // 否则子串
                    }
                    if (best > 0 && !picked.Contains(best)) picked.Add(best);
                }
            }
            if (picked.Count == 0)
            {
                for (int i = 1; i <= 3 && i < next; i++) picked.Add(i);
            }
            for (int i = 0; i < picked.Count; i++)
            {
                if (i == 0) Backpack1.Add(picked[i]);
                else Backpack2.Add(picked[i]);
            }
            if (Backpack2.Count == 0)
                for (int i = 2; i <= 3 && i < next; i++) Backpack2.Add(i);

            ClientTableLimit = next;   // 重编后上界就是 N
            return map;
        }

        private static void ReadIntArray(Dictionary<string, object> root, string key, int[] into)
        {
            object v;
            List<object> arr;
            if (into == null || !root.TryGetValue(key, out v)) return;
            arr = v as List<object>;
            if (arr == null) return;
            int n = Math.Min(arr.Count, into.Length);
            for (int i = 0; i < n; i++) into[i] = (int)MiniJson.ToDouble(arr[i]);
        }

        private static void ReadNumList(Dictionary<string, object> root, string key, double[] into)
        {
            object v;
            List<object> arr;
            if (into == null || !root.TryGetValue(key, out v)) return;
            arr = v as List<object>;
            if (arr == null) return;
            int n = Math.Min(arr.Count, into.Length);
            for (int i = 0; i < n; i++) into[i] = MiniJson.ToDouble(arr[i]);
        }

        private static void ReadIntList(Dictionary<string, object> root, string key, List<int> into)
        {
            object v;
            List<object> arr;
            if (!root.TryGetValue(key, out v)) return;
            arr = v as List<object>;
            if (arr == null) return;
            foreach (object o in arr) into.Add((int)MiniJson.ToDouble(o));
        }

        private static int Int(Dictionary<string, object> o, string key, int def)
        {
            object v;
            return o.TryGetValue(key, out v) ? (int)MiniJson.ToDouble(v) : def;
        }
        private static double Num(Dictionary<string, object> o, string key, double def)
        {
            object v;
            return o.TryGetValue(key, out v) ? MiniJson.ToDouble(v) : def;
        }
        private static string Str(Dictionary<string, object> o, string key, string def)
        {
            object v;
            return (o.TryGetValue(key, out v) && v is string) ? (string)v : def;
        }
        private static bool BoolVal(Dictionary<string, object> o, string key, bool def)
        {
            object v;
            if (!o.TryGetValue(key, out v)) return def;
            if (v is bool) return (bool)v;
            return v is double ? ((double)v != 0) : def;
        }
    }
}
