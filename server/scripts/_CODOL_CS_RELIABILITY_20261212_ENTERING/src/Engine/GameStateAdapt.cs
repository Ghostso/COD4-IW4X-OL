// CODOL Combat Server v0.1 -- gamestate 动态房间适配
//
// 逐行移植 C 参照实现 CODOL_SERVER_319_20261021/src/battle/gs_adapt.h:
//   header(mapName/gameType) 与 configstring[0] 的 \mapname\ / \g_gametype\ 一起改。
// 依据: 11-13 实机进图 run 的 gamestate 就是适配到房间地图(mp_cargoship)后下发的；
//       固定 fixture 的 mp_firingrange 会让客户端停在 clientState=7(设置游戏)。
using System;
using System.Collections.Generic;
using System.IO;

namespace Codol.Combat.Engine
{
    public static class GameStateAdapt
    {
        private const int MaxOut = 1200;

        public sealed class RoomCfg
        {
            public string Map, GameType, Mode;
            public int? Required, Max, Difficulty;
        }

        private static int? JsonInt(string json, string key)
        {
            string pat = "\"" + key + "\"";
            int p = json.IndexOf(pat, StringComparison.Ordinal);
            if (p < 0) return null;
            p = json.IndexOf(':', p + pat.Length);
            if (p < 0) return null;
            p++;
            while (p < json.Length && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) p++;
            int st = p;
            if (p < json.Length && (json[p] == '-' || (json[p] >= '0' && json[p] <= '9')))
            {
                p++;
                while (p < json.Length && json[p] >= '0' && json[p] <= '9') p++;
                int v;
                if (int.TryParse(json.Substring(st, p - st), out v)) return v;
            }
            return null;
        }

        /// <summary>读大厅下发的房间配置（地图/模式/人数/难度）。</summary>
        public static bool ResolveRoomCfg(ServerConfig cfg, out RoomCfg r)
        {
            r = null;
            if (cfg == null) return false;
            string json = null;
            try
            {
                if (!string.IsNullOrEmpty(cfg.GameStateRoomFile) && File.Exists(cfg.GameStateRoomFile))
                    json = File.ReadAllText(cfg.GameStateRoomFile);
            }
            catch { }
            // ★ 2026-12-11：固定文件缺省时，扫描 GameStateRoomDir 下**最新** active_room.json（=本局客户端所选图）。
            //   原实现只认固定文件 → 清空 gamestate_room_file 后 ForRoom 直接回退靶场 fixture（"先变靶场再BSP"）。
            if (json == null && !string.IsNullOrEmpty(cfg.GameStateRoomDir) && Directory.Exists(cfg.GameStateRoomDir))
            {
                try
                {
                    string best = null; DateTime bestT = DateTime.MinValue;
                    foreach (string sub in Directory.GetDirectories(cfg.GameStateRoomDir))
                    {
                        string f = Path.Combine(sub, "kit", "active_room.json");
                        if (!File.Exists(f)) continue;
                        DateTime t = File.GetLastWriteTimeUtc(f);
                        if (t >= bestT) { bestT = t; best = f; }
                    }
                    if (best != null) json = File.ReadAllText(best);
                }
                catch { }
            }
            if (json == null) return false;
            string map = JsonStr(json, "map");
            if (string.IsNullOrEmpty(map)) return false;
            r = new RoomCfg();
            r.Map = map;
            r.GameType = JsonStr(json, "game_type") ?? (map.StartsWith("coop_") ? "coop" : "tdm");
            r.Mode = JsonStr(json, "mode");
            r.Required = JsonInt(json, "required_players");
            r.Max = JsonInt(json, "max_players");
            r.Difficulty = JsonInt(json, "difficulty");
            return true;
        }

        // ---------------- 房间地图来源 ----------------
        /// <summary>读 active_room.json（最新 run 的 kit/ 下），或配置里的固定地图。</summary>
        public static bool ResolveRoom(ServerConfig cfg, out string map, out string gt)
        {
            map = null; gt = null;
            if (cfg == null) return false;
            if (!string.IsNullOrEmpty(cfg.GameStateMap))
            {
                map = cfg.GameStateMap.Trim();
                gt = string.IsNullOrEmpty(cfg.GameStateGameType) ? "coop" : cfg.GameStateGameType.Trim();
                return map.Length > 0;
            }
            string dir = cfg.GameStateRoomDir;
            // 1) 大厅显式下发的固定文件（首选）。
            try
            {
                if (!string.IsNullOrEmpty(cfg.GameStateRoomFile) && File.Exists(cfg.GameStateRoomFile))
                {
                    string json = File.ReadAllText(cfg.GameStateRoomFile);
                    map = JsonStr(json, "map");
                    gt = JsonStr(json, "game_type");
                    if (!string.IsNullOrEmpty(map))
                    {
                        if (string.IsNullOrEmpty(gt)) gt = map.StartsWith("coop_") ? "coop" : "tdm";
                        return true;
                    }
                }
            }
            catch { }
            if (string.IsNullOrEmpty(dir)) return false;
            try
            {
                if (!Directory.Exists(dir)) return false;
                string best = null; DateTime bestT = DateTime.MinValue;
                foreach (string sub in Directory.GetDirectories(dir))
                {
                    string f = Path.Combine(sub, "kit", "active_room.json");
                    if (!File.Exists(f)) continue;
                    DateTime t = File.GetLastWriteTimeUtc(f);
                    if (t >= bestT) { bestT = t; best = f; }
                }
                if (best == null) return false;
                string json = File.ReadAllText(best);
                map = JsonStr(json, "map");
                gt = JsonStr(json, "game_type");
                if (string.IsNullOrEmpty(map)) return false;
                if (string.IsNullOrEmpty(gt)) gt = map.StartsWith("coop_") ? "coop" : "tdm";
                return true;
            }
            catch { return false; }
        }

        private static string JsonStr(string json, string key)
        {
            string pat = "\"" + key + "\"";
            int p = json.IndexOf(pat, StringComparison.Ordinal);
            if (p < 0) return null;
            p = json.IndexOf(':', p + pat.Length);
            if (p < 0) return null;
            p++;
            while (p < json.Length && (json[p] == ' ' || json[p] == '\t' || json[p] == '\r' || json[p] == '\n')) p++;
            if (p >= json.Length || json[p] != '"') return null;
            p++;
            int q = json.IndexOf('"', p);
            if (q <= p) return null;
            return json.Substring(p, q - p);
        }

        // ---------------- 适配 ----------------
        /// <summary>房间图名 → BSP 基础名。本地 zone 目录规律: &lt;模式&gt;_mp_&lt;图&gt; → mp_&lt;图&gt;。</summary>
        public static string BaseMap(string map)
        {
            if (string.IsNullOrEmpty(map)) return map;
            int i = map.IndexOf("mp_", StringComparison.Ordinal);
            if (i > 0) return map.Substring(i);
            return map;
        }

        public static byte[] ForRoom(byte[] state, ServerConfig cfg, Net.Logger log)
        {
            if (state == null) return null;
            RoomCfg r;
            if (!ResolveRoomCfg(cfg, out r)) return state;
            string map = r.Map, gt = r.GameType;
            // ★ 2026-11-17：可用 gamestate_gametype 强制覆盖房间给的 gametype。
            //   动机：自定义房间下发的是 "war"，但 3.19 的 playlist 里 **从未出现 war**
            //   （真实值只有 sd/tdm/cha/clash/dom/ffa/... 见 playlist_rules_v797.txt），
            //   客户端没有 war 的 gametype 脚本 ⇒ 进图后跑到 gametype 武器 precache 阶段报错。
            if (cfg != null && !string.IsNullOrEmpty(cfg.GameStateGameType))
                gt = cfg.GameStateGameType.Trim();
            // gamestate 的 mapname 必须与房间/StartGame 的图一致；BSP 基础名只用于选本服资产。
            string bsp = BaseMap(map);
            try
            {
                string[] cand = new string[] {
                    Path.Combine("config", "maps", bsp + "-gamestate.bin"),
                    Path.Combine("config", bsp + "-gamestate.bin"),
                };
                foreach (string p in cand)
                {
                    if (File.Exists(p))
                    {
                        if (log != null) log.Info("GAMESTATE", "使用地图专属 gamestate: " + p);
                        return File.ReadAllBytes(p);
                    }
                }
            }
            catch { }
            // 房间给的人数/难度 → 合成 cs0。
            // [dvar 表] 2491=0 与 3056=2 是默认固定值（不随房间变），只有 2482(模式) 与 2485(人数) 房间相关。
            string cs0 = null;
            if (r.Required.HasValue || r.Max.HasValue || r.Difficulty.HasValue)
            {
                int modeEnum = (r.Mode == "coop" || gt == "coop") ? 2 : 0;
                cs0 = "\\2482\\" + modeEnum.ToString() +
                      "\\2485\\" + (r.Max ?? 12).ToString() +
                      "\\2490\\214" +
                      "\\2491\\0" +
                      "\\3056\\2" +
                      "\\g_gametype\\" + gt +
                      "\\g_hardcore\\0\\mapname\\" + map +
                      "\\scr_game_allowkillcam\\0\\scr_team_fftype\\0";
            }
            // gametype 武器 configstring 组（CS 索引 159 起）。
            // ★ 2026-11-17 依据（3.19 本地实测，不涉任何其它版本）：
            //   · 游戏内报错 `178 0 cobra_ffar_mp right` 里的 178 是 **configstring 索引**
            //   · `cobra_ffar_mp` 在 zone 的 `ncs_wep_common_gametype_mp` 名字池里序号 = 19
            //   · 178 − 19 = **159** ⇒ gametype 武器组基址 = 159，共 87 条（159..245）
            //   该组由 common_gametype_mp zone 定义，客户端加载 war 模式时会去读。
            var extras = new List<KeyValuePair<int, string>>();
            if (cfg != null && cfg.CsWeaponsEnable)
            {
                try
                {
                    string wp = Path.Combine("config", "cs_weapons.txt");
                    if (File.Exists(wp))
                    {
                        foreach (string ln in File.ReadAllLines(wp))
                        {
                            string s = ln.Trim();
                            if (s.Length == 0 || s.StartsWith("#")) continue;
                            // 两种写法：
                            //   "<索引> <名字>"  —— 显式索引（推荐）
                            //   "<名字>"        —— 按出现顺序从 159 递增
                            int sp = s.IndexOf(' ');
                            int idx;
                            string name;
                            if (sp > 0 && int.TryParse(s.Substring(0, sp), out idx))
                            {
                                name = s.Substring(sp + 1).Trim();
                            }
                            else
                            {
                                idx = 159 + extras.Count;
                                name = s;
                            }
                            if (idx <= 0 || name.Length == 0) continue;
                            if (extras.Count >= 200) break;
                            extras.Add(new KeyValuePair<int, string>(idx, name));
                        }
                    }
                }
                catch { }
            }
            byte[] a = Adapt(state, map, gt, cs0, extras);
            if (a == null)
            {
                if (log != null) log.Warn("GAMESTATE", "动态适配失败，沿用 fixture 地图");
                return state;
            }
            // ★ 2026-12-11：configStringChecksum 必须是客户端在该 install 上期望的 0xFFB56D7E
            //   （C 桩实机定值；原样写回 fixture 的 0x62F0CDCD → 客户端 BSP 报错="先变靶场再BSP"）。
            //   偏移 = 4B0 + cmd(3) + u32 ver + map\0 + gt\0 之后；用扫描 cstr 定位更稳。
            if (a.Length > 20 && a[4] == 3)
            {
                int fp = 9;
                while (fp < a.Length && a[fp] != 0) fp++; fp++;   // skip map cstr
                while (fp < a.Length && a[fp] != 0) fp++; fp++;   // skip gt cstr
                if (fp + 4 <= a.Length) { a[fp] = 0x7E; a[fp + 1] = 0x6D; a[fp + 2] = 0xB5; a[fp + 3] = 0xFF; }
            }
            if (log != null) log.Info("GAMESTATE", "gamestate 适配: 房间图=" + map + " (资产用 BSP=" + bsp + ") gt=" + gt +
                                             " req=" + (r.Required.HasValue ? r.Required.ToString() : "-") +
                                             " max=" + (r.Max.HasValue ? r.Max.ToString() : "-") +
                                             " diff=" + (r.Difficulty.HasValue ? r.Difficulty.ToString() : "-") +
                                             " (" + state.Length + "B -> " + a.Length + "B)");
            return a;
        }

        /// <summary>等价于 _gs_adapt_dynamic；失败返回 null。</summary>
        public static byte[] Adapt(byte[] s, string roomMap, string roomGt, string cs0Override = null,
                                   List<KeyValuePair<int, string>> extras = null)
        {
            if (s == null || s.Length < 16 || string.IsNullOrEmpty(roomMap)) return null;
            int n = s.Length, pos = 4;
            if (pos + 1 > n || s[pos] != 3) return null;
            pos++;
            if (pos + 4 > n) return null;
            uint hdrVer = BitConverter.ToUInt32(s, pos); pos += 4;
            while (pos < n && s[pos] != 0) pos++;
            if (pos >= n) return null;
            pos++;
            while (pos < n && s[pos] != 0) pos++;
            if (pos >= n) return null;
            pos++;
            if (pos + 4 > n) return null;
            uint hdrField4 = BitConverter.ToUInt32(s, pos); pos += 4;

            int blockStart = pos;
            if (pos + 3 > n || s[pos] != 4) return null;
            pos++;
            int count = s[pos] | (s[pos + 1] << 8); pos += 2;
            if (count > 4096) return null;

            long bit = (long)pos * 8;
            int end = pos;
            var blk = new WB();
            var blk0 = new WB();
            blk0.Byte(4); blk0.Short((uint)count);

            long prev = -1;
            var ents = new List<KeyValuePair<int, string>>();
            for (int i = 0; i < count; i++)
            {
                uint seq;
                if (!RBits(s, n, ref bit, ref end, 1, out seq)) return null;
                long idx;
                if (seq != 0) idx = prev + 1;
                else
                {
                    uint v;
                    if (!RBits(s, n, ref bit, ref end, 14, out v)) return null;
                    idx = v;
                }
                string val;
                if (!RCstr(s, n, ref end, out val)) return null;

                blk0.Index((uint)idx, (uint)prev);
                blk0.Cstr(val);
                if (idx == 0 && cs0Override != null)
                {
                    val = cs0Override;
                }
                else if (idx == 0)
                {
                    val = CsReplaceKv(val, "mapname", roomMap) ?? val;
                    val = CsReplaceKv(val, "g_gametype", roomGt) ?? val;
                }
                ents.Add(new KeyValuePair<int, string>((int)idx, val));
                prev = idx;
            }
            if (extras != null)
            {
                foreach (var e in extras)
                    if (e.Key > 0 && !string.IsNullOrEmpty(e.Value)) ents.Add(e);
            }
            ents.Sort(delegate (KeyValuePair<int, string> a, KeyValuePair<int, string> b) { return a.Key.CompareTo(b.Key); });
            if (ents.Count > 65535) return null;
            blk.Byte(4); blk.Short((uint)ents.Count);
            long prev2 = -1;
            foreach (var e in ents)
            {
                blk.Index((uint)e.Key, (uint)prev2);
                blk.Cstr(e.Value);
                prev2 = e.Key;
            }

            int tailStart = blockStart + blk0.Len;
            if (tailStart > n) return null;
            int tailLen = n - tailStart;

            int outLen = 4 + 1 + 4 + roomMap.Length + 1 + roomGt.Length + 1 + 4 + blk.Len + tailLen;
            if (outLen > MaxOut) return null;
            byte[] o = new byte[outLen];
            pos = 4;
            o[pos++] = 3;
            Buffer.BlockCopy(BitConverter.GetBytes(hdrVer), 0, o, pos, 4); pos += 4;
            Buffer.BlockCopy(System.Text.Encoding.ASCII.GetBytes(roomMap), 0, o, pos, roomMap.Length); pos += roomMap.Length;
            o[pos++] = 0;
            Buffer.BlockCopy(System.Text.Encoding.ASCII.GetBytes(roomGt), 0, o, pos, roomGt.Length); pos += roomGt.Length;
            o[pos++] = 0;
            Buffer.BlockCopy(BitConverter.GetBytes(hdrField4), 0, o, pos, 4); pos += 4;
            Buffer.BlockCopy(blk.Data, 0, o, pos, blk.Len); pos += blk.Len;
            Buffer.BlockCopy(s, tailStart, o, pos, tailLen);
            return o;
        }

        private static string CsReplaceKv(string buf, string key, string newVal)
        {
            string pat = "\\" + key + "\\";
            int hit = buf.IndexOf(pat, StringComparison.Ordinal);
            if (hit < 0) return null;
            int valStart = hit + pat.Length;
            int valEnd = buf.IndexOf('\\', valStart);
            if (valEnd < 0) return null;
            return buf.Substring(0, hit) + pat + newVal + buf.Substring(valEnd);
        }

        // ---------------- 位/字节双游标（与 gs_adapt.h 等价） ----------------
        private static bool RBits(byte[] d, int n, ref long bit, ref int end, int width, out uint v)
        {
            v = 0;
            for (int i = 0; i < width; i++)
            {
                if ((bit & 7) == 0)
                {
                    if (end >= n) return false;
                    bit = (long)end * 8;
                    end++;
                }
                v |= (uint)((d[bit >> 3] >> (int)(bit & 7)) & 1u) << i;
                bit++;
            }
            return true;
        }

        private static bool RCstr(byte[] d, int n, ref int end, out string v)
        {
            int st = end;
            while (end < n && d[end] != 0) end++;
            if (end >= n) { v = null; return false; }
            v = System.Text.Encoding.ASCII.GetString(d, st, end - st);
            end++;
            return true;
        }

        private sealed class WB
        {
            public readonly byte[] Data = new byte[MaxOut];
            public int Len;
            private long _bit;

            public void Byte(uint v) { if (Len < MaxOut) Data[Len++] = (byte)v; }
            public void Short(uint v) { Byte(v & 0xFF); Byte((v >> 8) & 0xFF); }
            public void Cstr(string s) { for (int i = 0; i < s.Length; i++) Byte((byte)s[i]); Byte(0); }

            public void Bits(uint v, int width)
            {
                for (int i = 0; i < width; i++)
                {
                    if ((_bit & 7) == 0)
                    {
                        _bit = (long)Len * 8;
                        Byte(0);
                    }
                    if ((_bit >> 3) < Len)
                        Data[_bit >> 3] |= (byte)(((v >> i) & 1u) << (int)(_bit & 7));
                    _bit++;
                }
            }

            public void Index(uint idx, uint prev)
            {
                if (idx == prev + 1) Bits(1, 1);
                else { Bits(0, 1); Bits(idx, 14); }
            }
        }
    }
}
