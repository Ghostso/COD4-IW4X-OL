// 对比：同一 fixture 适配到两个图，输出逐字节 diff
using System;
using System.IO;
using Codol.Combat.Engine;

class Probe
{
    static void Main()
    {
        byte[] s = File.ReadAllBytes(@"config\firingrange-gamestate.bin");
        Console.WriteLine("input = " + s.Length + "B");

        byte[] car = GameStateAdapt.Adapt(s, "mp_cargoship", "war", null, null);
        byte[] kil = GameStateAdapt.Adapt(s, "mp_killhouse_sh", "war", null, null);
        Console.WriteLine("cargoship = " + car.Length + "B");
        Console.WriteLine("killhouse = " + kil.Length + "B");
        Console.WriteLine();

        Dump("cargoship", car);
        Console.WriteLine();
        Dump("killhouse", kil);
    }

    static void Dump(string tag, byte[] a)
    {
        int p = 4;
        if (a[p] != 3) { Console.WriteLine(tag + ": bad marker"); return; }
        p++;
        uint ver = BitConverter.ToUInt32(a, p); p += 4;
        int ms = p; while (a[p] != 0) p++; string map = System.Text.Encoding.ASCII.GetString(a, ms, p - ms); p++;
        int gs = p; while (a[p] != 0) p++; string gt = System.Text.Encoding.ASCII.GetString(a, gs, p - gs); p++;
        uint f4 = BitConverter.ToUInt32(a, p); p += 4;
        Console.WriteLine("--- " + tag + " ---");
        Console.WriteLine("ver=" + ver + " map=[" + map + "] gt=[" + gt + "] f4=0x" + f4.ToString("X8"));
        Console.WriteLine("blkMark=0x" + a[p].ToString("X2"));
        p++;
        int cnt = a[p] | (a[p + 1] << 8); p += 2;
        Console.WriteLine("count=" + cnt + " bodyAt=" + p);

        long bit = (long)p * 8; int end = p;
        long prev = -1;
        for (int i = 0; i < cnt; i++)
        {
            uint seq = RBits(a, ref bit, ref end, 1);
            long idx = seq != 0 ? prev + 1 : RBits(a, ref bit, ref end, 14);
            int st = end; while (end < a.Length && a[end] != 0) end++;
            string val = System.Text.Encoding.ASCII.GetString(a, st, end - st); end++;
            Console.WriteLine("  cs[" + idx + "] = [" + val + "]");
            prev = idx;
        }
        Console.WriteLine("  tail " + (a.Length - end) + "B: " +
            BitConverter.ToString(a, end).Replace("-", " "));
    }

    static uint RBits(byte[] d, ref long bit, ref int end, int width)
    {
        uint v = 0;
        for (int i = 0; i < width; i++)
        {
            if ((bit & 7) == 0) { bit = (long)end * 8; end++; }
            v |= (uint)((d[bit >> 3] >> (int)(bit & 7)) & 1) << i;
            bit++;
        }
        return v;
    }
}
