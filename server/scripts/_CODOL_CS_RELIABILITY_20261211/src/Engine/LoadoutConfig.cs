// CODOL Combat Server v0.1 -- 玩家背包(loadout)与角色同步
//
// 范围（用户 2026-12-12 定界）：战斗服**不做商城**，但必须同步玩家的
// 背包（custom1/custom2 的武器/弹药）与角色（characterIndex + 12 个角色物品）。
//
// 数据来源：大厅/booking 侧的 loadout 记录（客户端侧布局见报告 241：160B =
// 8B owner key + 4×7 字武器组 = 2 classes × 2 weapons × (1 武器 + 6 附件)，
// 字 12..23 = 角色物品 12 项，另有 characterIndex）。控制面 DedicatedControl
// 的 CaptureLoadout/SessionStart/UpdateLoadout 会把它送进战斗服；在控制面
// 载荷规格补齐前，本文件提供同构的本地边车（lobby 可直接写），字段一一对应。
//
// 文件示例（config/loadout.json）：
// {
//   "backpack": 1,
//   "character_index": 0,
//   "character_items": [0,0,0,0,0,0,0,0,0,0,0,0],
//   "classes": [
//     { "name": "custom1",
//       "weapons": [ {"id":1156,"clip":30,"reserve":90,"attachments":[0,0,0,0,0,0]},
//                    {"id":585, "clip":0, "reserve":0, "attachments":[0,0,0,0,0,0]} ] },
//     { "name": "custom2",
//       "weapons": [ {"id":1157,...}, {"id":317,...} ] }
//   ]
// }
using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using Codol.Combat.Net;

namespace Codol.Combat.Engine
{
    public sealed class LoadoutWeapon
    {
        public int Id;
        /// <summary>武器名（优先于 Id 解析；不受紧凑重编顺序影响）。</summary>
        public string Name = "";
        public int Clip = -1;      // -1 = 用 weaponDef 的容量
        public int Reserve = -1;   // -1 = 用 weaponDef 的备弹
        public int[] Attachments = new int[6];

        public LoadoutWeapon() { }
        public LoadoutWeapon(int id) { Id = id; }
    }

    public sealed class LoadoutClass
    {
        public string Name = "";
        public List<LoadoutWeapon> Weapons = new List<LoadoutWeapon>();
    }

    public sealed class LoadoutConfig
    {
        public int Backpack = 1;
        public int CharacterIndex = 0;
        public int[] CharacterItems = new int[12];
        /// <summary>
        /// 可选：角色 384 位装备掩码的 12 个 u32（客户端按"装备 item id -> 角色 optionList
        /// 下标"解释）。缺省 = 全 0，由客户端用该角色默认套装 —— 绝不能把原始 item id 当掩码。
        /// </summary>
        public bool HasCharacterMask;
        public int[] CharacterMask = new int[12];
        public List<LoadoutClass> Classes = new List<LoadoutClass>();
        public string Source = "";

        /// <summary>背包号归一化（1/2）；侧车与控制面共用，避免两条入口给出不同值。</summary>
        public static int NormalizeBackpack(int b)
        {
            return b == 2 ? 2 : 1;
        }

        /// <summary>读 loadout.json；文件不存在/非法 → null（调用方保持原有默认背包）。</summary>
        public static LoadoutConfig Load(string path, Logger log)
        {
            if (string.IsNullOrEmpty(path) || !File.Exists(path)) return null;
            try
            {
                return Parse(File.ReadAllText(path), path, log);
            }
            catch (Exception e)
            {
                if (log != null) log.Warn("LOADOUT", "读取 " + path + " 失败: " + e.Message);
                return null;
            }
        }

        public static LoadoutConfig Parse(string text, string source, Logger log)
        {
            Dictionary<string, object> root = MiniJson.Parse(text) as Dictionary<string, object>;
            if (root == null) throw new FormatException("loadout root is not an object");
            LoadoutConfig c = new LoadoutConfig();
            c.Source = source ?? "";
            object v;
            if (root.TryGetValue("backpack", out v) && v != null) c.Backpack = NormalizeBackpack(ToInt(v, 1));
            if (root.TryGetValue("character_index", out v) && v != null) c.CharacterIndex = ToInt(v, 0);
            if (root.TryGetValue("character_items", out v))
            {
                List<object> arr = v as List<object>;
                if (arr != null)
                    for (int i = 0; i < 12 && i < arr.Count; i++) c.CharacterItems[i] = ToInt(arr[i], 0);
            }
            if (root.TryGetValue("character_mask", out v))
            {
                List<object> arr = v as List<object>;
                if (arr != null && arr.Count >= 12)
                {
                    for (int i = 0; i < 12; i++) c.CharacterMask[i] = ToInt(arr[i], 0);
                    c.HasCharacterMask = true;
                }
            }
            if (root.TryGetValue("classes", out v))
            {
                List<object> arr = v as List<object>;
                if (arr != null)
                {
                    foreach (object o in arr)
                    {
                        Dictionary<string, object> d = o as Dictionary<string, object>;
                        if (d == null) continue;
                        LoadoutClass lc = new LoadoutClass();
                        object n;
                        if (d.TryGetValue("name", out n) && n is string) lc.Name = (string)n;
                        object ws;
                        if (d.TryGetValue("weapons", out ws))
                        {
                            List<object> wa = ws as List<object>;
                            if (wa != null)
                            {
                                foreach (object wo in wa)
                                {
                                    Dictionary<string, object> wd = wo as Dictionary<string, object>;
                                    if (wd == null) continue;
                                    LoadoutWeapon w = new LoadoutWeapon();
                                    object wv;
                                    if (wd.TryGetValue("id", out wv) && wv != null) w.Id = ToInt(wv, 0);
                                    if (wd.TryGetValue("name", out wv) && wv is string) w.Name = ((string)wv).Trim();
                                    if (wd.TryGetValue("clip", out wv) && wv != null)
                                    {
                                        int cl = ToInt(wv, -1);
                                        w.Clip = cl < 0 ? -1 : Math.Min(cl, 0xFFFE);   // 0xFFFF 保留为“缺省”
                                    }
                                    if (wd.TryGetValue("reserve", out wv) && wv != null)
                                    {
                                        int rs = ToInt(wv, -1);
                                        w.Reserve = rs < 0 ? -1 : Math.Min(rs, 0xFFFE);
                                    }
                                    if (wd.TryGetValue("attachments", out wv))
                                    {
                                        List<object> aa = wv as List<object>;
                                        if (aa != null)
                                            for (int k = 0; k < 6 && k < aa.Count; k++) w.Attachments[k] = ToInt(aa[k], 0);
                                    }
                                    if (w.Id > 0 || !string.IsNullOrEmpty(w.Name)) lc.Weapons.Add(w);
                                }
                            }
                        }
                        if (lc.Weapons.Count > 0) c.Classes.Add(lc);
                    }
                }
            }
            if (log != null)
                log.Info("LOADOUT", "已加载 " + (source ?? "?") + ": classes=" + c.Classes.Count +
                                    " backpack=" + c.Backpack + " character_index=" + c.CharacterIndex);
            return c;
        }

        private static int ToInt(object o, int dflt)
        {
            try
            {
                if (o is double) return (int)Math.Round((double)o);
                if (o is string) { int r; if (int.TryParse((string)o, NumberStyles.Integer, CultureInfo.InvariantCulture, out r)) return r; }
            }
            catch { }
            return dflt;
        }

        public LoadoutClass ClassForBackpack(int backpack)
        {
            if (Classes.Count == 0) return null;
            // custom1 → 第 1 个含 "custom1" 的 class；custom2 → "custom2"；否则按序号。
            for (int i = 0; i < Classes.Count; i++)
                if (!string.IsNullOrEmpty(Classes[i].Name) &&
                    string.Equals(Classes[i].Name, "custom" + backpack, StringComparison.OrdinalIgnoreCase))
                    return Classes[i];
            int idx = backpack - 1;
            if (idx >= 0 && idx < Classes.Count) return Classes[idx];
            return Classes[0];
        }

        /// <summary>把当前背包对应的 class 写进装备；角色字段写进玩家状态。</summary>
        public bool ApplyTo(ClientSession s, Logger log)
        {
            if (s == null) return false;
            // 角色字段与装备独立：即使没有 class（class_count=0 / 只有 name 的条目被跳过），
            // 角色索引与 12 个角色物品仍然要同步。
            if (s.Player != null)
            {
                s.Player.CharacterIndex = CharacterIndex;
                for (int i = 0; i < 12; i++) s.Player.CharacterItems[i] = CharacterItems[i];
            }
            if (s.Equipment == null) return false;
            LoadoutClass lc = ClassForBackpack(s.Equipment.Backpack);
            if (lc == null)
            {
                if (log != null) log.Warn("LOADOUT", "loadout 没有可用 class（只同步角色） slot=" + s.Slot);
                return false;
            }
            List<int> ids = new List<int>();
            List<int> clips = new List<int>();
            List<int> reserves = new List<int>();
            foreach (LoadoutWeapon w in lc.Weapons)
            {
                int id = w.Id;
                if (!string.IsNullOrEmpty(w.Name) && s.Equipment.Registry != null)
                {
                    int byName = s.Equipment.Registry.FindByName(w.Name);
                    if (byName > 0) id = byName;
                }
                if (id <= 0) continue;   // 无法解析的条目跳过，绝不静默替换成默认武器
                ids.Add(id);
                clips.Add(w.Clip);
                reserves.Add(w.Reserve);
            }
            if (ids.Count == 0)
            {
                if (log != null) log.Warn("LOADOUT", "loadout class 无有效武器（只同步角色） slot=" + s.Slot);
                return false;
            }
            s.Equipment.ApplyBackpackWeapons(ids, clips, reserves);
            if (log != null)
                log.Info("LOADOUT", "应用背包 custom" + s.Equipment.Backpack + " (" + lc.Name + "): weapons=" +
                                    string.Join(",", ids.ConvertAll(x => x.ToString()).ToArray()) +
                                    " characterIndex=" + CharacterIndex + " slot=" + s.Slot);
            return true;
        }
    }
}
