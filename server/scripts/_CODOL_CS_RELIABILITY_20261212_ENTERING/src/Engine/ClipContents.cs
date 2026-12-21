// CODOL Combat Server v0.1 -- clipmap contents（碰撞内容类型）位义与过滤
//
// 证据分级（见 RE_319_COPY_20261115/PMOVE_MILESTONE_20261115.md 里程碑 9/10）：
//   [RE] 3.19 镜像自带材料关键字表（VA 0x00E51548 起，20B/项：name / contentFlags / surfaceFlags），
//        直接给出每位含义（低权威的 CoD4x 命名到此只用来对齐叫法）：
//          clipmissile=0x80  clipshot=0x2000  playerclip=0x10000  monsterclip=0x20000
//          canshootclip=0x40  vehicleclip=0x200  itemclip=0x400  ai_nosight=0x1000
//          aiclipallowdeath=0x4  water=0x20  sky=0x800  nodrop=0x80000000
//          detail=0x8000000  structural=0x10000000  mantleOn/mantleOver=0x1000000
//        注意：**detail=0x08000000，不是 solid** —— 与 30 个 clip brush 全都带这一位的事实一致。
//   [RE] 客户端玩家移动 trace 的实参：0x0054258D / 0x00543105 `push 0x02814011`
//        （另一处 0x00544E6A `push 0x0280EA31`）。镜像里有 "MASK_PLAYERSOLID" 同名字符串。
//        其中 0x1=SOLID、0x10000=PLAYERCLIP、0x2000=CLIPSHOT 已由关键字表确证；
//        另含 0x02000000 / 0x00800000 / 0x4000 / 0x10 四个位，关键字表里**没有对应名字**，
//        本文件不对它们命名，只随 mask 一起带上（等价于引擎行为）。
//   [RE] 子弹 trace 实参常见值 0x02806001（0x522633 / 0x53F3FF 等调用点）。
//   [数据] 3.19 的 coop_train clipmap 里实际出现 4 个 contents 值：
//          0x08010000 / 0x08028C0 / 0x08033240 / 0x08030200
//   [数据] 与 script_brushmodel targetname 的对应（CODOL 自己的地图数据）：
//          clip_player / cqb_prone_clip / practice_clip / me0_auto17 … → 0x08010000
//          cqb_gate_clip / me0_auto16                                → 0x08028C0
//          me0_auto15                                                → 0x08033240
//   ⇒ 0x08010000 = DETAIL|PLAYERCLIP（挡玩家）
//      0x08028C0  = DETAIL|CANSHOTCLIP|MISSILECLIP|SKY|CLIPSHOT（只挡子弹，**不挡玩家**）
//      0x08033240 = DETAIL|…|PLAYERCLIP|MONSTERCLIP|…（全挡）
//      0x08030200 = DETAIL|PLAYERCLIP|MONSTERCLIP|VEHICLECLIP
//
// ★ 剩余不确定点：关键字表只列材料关键字，`solid` 组合本身没有名字项；世界实心 brush 的
//   contents 也不在 clip 体积 fixture 里。mask 因此仍可配置（collision_contents）。
namespace Codol.Combat.Engine
{
    public static class ClipContents
    {
        public const int Solid = 0x1;
        public const int AiclipAllowDeath = 0x4;
        public const int Water = 0x20;
        public const int CanShotClip = 0x40;
        public const int MissileClip = 0x80;
        public const int VehicleClip = 0x200;
        public const int ItemClip = 0x400;
        public const int Sky = 0x800;
        public const int AiNoSight = 0x1000;
        public const int ClipShot = 0x2000;      // 挡子弹
        public const int PlayerClip = 0x10000;
        public const int MonsterClip = 0x20000;
        public const int Mantle = 0x1000000;
        public const int Detail = unchecked((int)0x08000000);
        public const int Structural = 0x10000000;

        /// <summary>
        /// [RE] 客户端玩家移动的 mask：0x0054258D / 0x00543105 push 0x02814011。
        /// = SOLID|PLAYERCLIP 再加 0x02000000 / 0x00800000 / 0x4000 / 0x10（关键字表无名字）。
        /// </summary>
        public const int PlayerSolid = 0x02814011;

        /// <summary>[RE] 客户端子弹 trace 的常见 mask（0x522633 / 0x53F3FF 等）。</summary>
        public const int Bullet = 0x02806001;

        public const int All = unchecked((int)0xFFFFFFFF);

        public static bool Blocks(int contents, int mask)
        {
            return (contents & mask) != 0;
        }

        public static string Name(int contents)
        {
            if (contents == 0) return "0";
            System.Text.StringBuilder sb = new System.Text.StringBuilder();
            int[] bits = { Solid, AiclipAllowDeath, Water, CanShotClip, MissileClip, VehicleClip, ItemClip,
                           Sky, AiNoSight, ClipShot, PlayerClip, MonsterClip, Mantle, Detail, Structural };
            string[] names = { "SOLID", "AICLIPALLOWDEATH", "WATER", "CANSHOTCLIP", "MISSILECLIP", "VEHICLECLIP",
                               "ITEMCLIP", "SKY", "AI_NOSIGHT", "CLIPSHOT", "PLAYERCLIP", "MONSTERCLIP",
                               "MANTLE", "DETAIL", "STRUCTURAL" };
            int rest = contents;
            for (int i = 0; i < bits.Length; i++)
            {
                if ((rest & bits[i]) == 0) continue;
                if (sb.Length > 0) sb.Append('|');
                sb.Append(names[i]);
                rest &= ~bits[i];
            }
            if (rest != 0)
            {
                if (sb.Length > 0) sb.Append('|');
                sb.Append("0x" + ((uint)rest).ToString("X8"));
            }
            return sb.ToString();
        }

        /// <summary>
        /// 解析 mask：支持 "all" / "solid" / "player" / "playerclip" / "bullet" /
        /// 十进制或 0x 十六进制 / 用 | 或 + 连接的组合。
        /// </summary>
        public static bool TryParse(string text, out int mask)
        {
            mask = 0;
            if (text == null) return false;
            string s = text.Trim();
            if (s.Length == 0) return false;
            string[] parts = s.Split(new char[] { '|', '+' }, System.StringSplitOptions.RemoveEmptyEntries);
            int acc = 0;
            for (int i = 0; i < parts.Length; i++)
            {
                string p = parts[i].Trim();
                int v;
                if (TryOne(p, out v)) acc |= v;
                else return false;
            }
            mask = acc;
            return true;
        }

        private static bool TryOne(string p, out int v)
        {
            v = 0;
            switch (p.ToLowerInvariant())
            {
                case "all": v = All; return true;
                case "zero": v = 0; return true;
                case "solid": v = Solid; return true;
                case "player": case "playerclip": case "playersolid": v = PlayerSolid; return true;
                case "bullet": case "shot": v = Bullet; return true;
                case "monsterclip": v = MonsterClip; return true;
                case "clipshot": v = ClipShot; return true;
                case "missileclip": v = MissileClip; return true;
                case "canshotclip": v = CanShotClip; return true;
                case "vehicleclip": v = VehicleClip; return true;
            }
            if (p.StartsWith("0x", System.StringComparison.OrdinalIgnoreCase))
            {
                int parsed;
                if (int.TryParse(p.Substring(2), System.Globalization.NumberStyles.HexNumber,
                                 System.Globalization.CultureInfo.InvariantCulture, out parsed))
                {
                    v = parsed;
                    return true;
                }
                return false;
            }
            return int.TryParse(p, System.Globalization.NumberStyles.Integer,
                                System.Globalization.CultureInfo.InvariantCulture, out v);
        }
    }
}
