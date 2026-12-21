#include "ol_weapondefs.h"
#include <math.h>
#include <stddef.h>
#include <string.h>
#include <stdio.h>

/* byte-for-byte copy of the frozen reference table */
static const ol_weapondef_t g_firingrange[] = {
#include "ol_weapondefs_firingrange.inc"
};
static const int g_firingrange_count =
    (int)(sizeof(g_firingrange) / sizeof(g_firingrange[0]));

/* Loadout weapons used by the host equipment module (base indexes
 * 309/106/1157/1158/317).  Values extracted from
 * fixtures/common_mp_weapondefs_20261023.json. */
static const ol_weapondef_t g_host_extra[] = {
    {"ak47ssblack_mp", 30, 96, 2304, 3000, 1583, 45, 41, 33, 0,
     1600.0f, 2250.0f, 1.05f, 1.10f, 0.0f,
     {1,1,1.2f,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0},
     {45,41,33,0,0,33}, {1600.0f,1601.0f,2250.0f,0,0,3000.0f}},
    {"csg12sscny_mp", 6, 192, 2200, 2599, 1649, 50, 10, 10, 0,
     230.0f, 346.0f, 1.0f, 1.0f, 0.0f,
     {1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0},
     {50,10,10,0,0,8}, {230.0f,345.0f,346.0f,0,0,365.0f}},
    {"vector_mp", 36, 59, 2000, 2609, 1299, 33, 22, 22, 0,
     800.0f, 1250.0f, 4.0f, 1.10f, 0.0f,
     {1,1,1.1f,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0},
     {33,22,22,0,0,18}, {800.0f,801.0f,1250.0f,0,0,1251.0f}},
    /* custom2 slot 2 (base 1158, 15 rounds, semi): M9 pistol, not the vector. */
    {"m9gold_mp", 15, 90, 1799, 2000, 1350, 50, 45, 45, 33,
     275.0f, 700.0f, 1.0f, 1.0f, 0.0f,
     {1,1.4f,1.4f,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0},
     {50,45,45,33,24,19}, {275.0f,276.0f,700.0f,701.0f,900.0f,1200.0f}},
    /* custom2 slot 3 (base 317, capacity 0, 800 ms): melee knife. */
    {"defaultknife_mp", 0, 800, 0, 0, 0, 0, 0, 0, 0,
     999999.0f, 0.0f, 0.0f, 0.0f, 0.0f,
     {0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0},
     {0,0,0,0,0,0}, {999999.0f,0,0,0,0,999999.125f}},
};

const ol_weapondef_t *ol_weapondef_find(const char *name)
{
    int i;
    if (!name) return NULL;
    for (i = 0; i < g_firingrange_count; ++i)
        if (strcmp(g_firingrange[i].name, name) == 0)
            return &g_firingrange[i];
    for (i = 0; i < (int)(sizeof(g_host_extra) / sizeof(g_host_extra[0])); ++i)
        if (strcmp(g_host_extra[i].name, name) == 0)
            return &g_host_extra[i];
    return NULL;
}

const ol_weapondef_t *ol_weapondef_for_base(int base)
{
    switch (base) {
    case 106:  return ol_weapondef_find("ak47ssblack_mp");
    case 309:  return ol_weapondef_find("csg12sscny_mp");
    case 1157: return ol_weapondef_find("vector_mp");
    case 1158: return ol_weapondef_find("m9gold_mp");
    case 317:  return ol_weapondef_find("defaultknife_mp");
    default:   return NULL;                              /* explicit unknown */
    }
}

/* Sparse six-tier curve: zero damage tier inherits the previous active tier;
 * zero ranges are unused slots; beyond the last positive range the last active
 * tier still applies (no hard cutoff). */
int ol_weapondef_damage_at_distance(const ol_weapondef_t *def,
                                    float distance, int player_damage)
{
    int i, active = -1, last = -1;
    (void)player_damage;
    if (!def) return 0;
    for (i = 0; i < OL_WEAPON_DAMAGE_TIERS; ++i) {
        if (def->damage_tiers[i] != 0) active = i;
        if (def->damage_ranges[i] > 0.0f) last = i;
        if (def->damage_ranges[i] > 0.0f && distance <= def->damage_ranges[i]) {
            if (active >= 0) return def->damage_tiers[active];
            break;
        }
    }
    if (active >= 0) return def->damage_tiers[active];
    if (last >= 0) return def->damage_tiers[last];
    return def->damage;
}

int ol_weapondef_damage_for_hit(const ol_weapondef_t *def, float distance,
                                int player_damage, int hitloc)
{
    float multiplier;
    int base;
    if (!def || hitloc < 0 || hitloc >= OL_HITLOC_COUNT)
        return ol_weapondef_damage_at_distance(def, distance, player_damage);
    base = ol_weapondef_damage_at_distance(def, distance, player_damage);
    multiplier = def->location_damage_multipliers[hitloc];
    if (multiplier <= 0.0f) return base;
    return (int)floorf((float)base * multiplier + 0.5f);
}

int ol_weapondef_selftest(void)
{
    int fails = 0;
    const ol_weapondef_t *m4 = ol_weapondef_find("m4a1tech_mp");
    const ol_weapondef_t *ak = ol_weapondef_find("ak47_mp");
    const ol_weapondef_t *mp5 = ol_weapondef_find("mp5k_mp");
    if (!m4 || !ak || !mp5) return 1;

    if (!(m4->clip_size == 30 && m4->fire_time_ms == 71)) fails++;
    if (!(m4->damage == 33 && m4->reload_ms == 2029 && m4->reload_empty_ms == 2799)) fails++;
    if (!(m4->location_damage_multipliers[OL_HITLOC_HEAD] == 1.2f)) fails++;
    if (!(ak->clip_size == 30 && ak->fire_time_ms == 96 && ak->damage == 45)) fails++;
    if (!(mp5->clip_size == 30 && mp5->fire_time_ms == 74 && mp5->damage == 40)) fails++;
    if (!(m4->damage_tiers[0] == 33 && m4->damage_tiers[5] == 24)) fails++;
    if (!(m4->damage_ranges[0] == 500.0f && m4->damage_ranges[2] == 1800.0f)) fails++;
    if (!(ak->damage_tiers[0] == 45 && ak->damage_tiers[2] == 33)) fails++;
    if (!(mp5->damage_tiers[0] == 40 && mp5->damage_tiers[5] == 18)) fails++;

    if (ol_weapondef_damage_at_distance(m4, 100.0f, 1) != 33) fails++;
    if (ol_weapondef_damage_at_distance(m4, 4000.0f, 1) != 24) fails++;
    if (ol_weapondef_damage_at_distance(ak, 1000.0f, 1) != 45) fails++;
    if (ol_weapondef_damage_at_distance(ak, 2250.0f, 1) != 33) fails++;
    if (ol_weapondef_damage_at_distance(mp5, 1600.0f, 1) != 18) fails++;
    if (ol_weapondef_damage_for_hit(m4, 100.0f, 1, OL_HITLOC_HEAD) != 40) fails++;
    if (ol_weapondef_damage_for_hit(ak, 100.0f, 1, OL_HITLOC_HEAD) != 54) fails++;
    if (ol_weapondef_damage_for_hit(mp5, 100.0f, 1, OL_HITLOC_HEAD) != 44) fails++;

    /* host extras used by the equipment module */
    if (!ol_weapondef_for_base(106) || !ol_weapondef_for_base(309) ||
        !ol_weapondef_for_base(1157) || !ol_weapondef_for_base(1158) ||
        !ol_weapondef_for_base(317)) fails++;
    if (ol_weapondef_for_base(9999) != NULL) fails++;

    /* Table-wide content check (both tables): every entry must have a name,
     * non-negative counts/timers, and a damage curve that never rises with
     * distance (zero tiers inherit the previous active tier).  This guards
     * the evidence tables against copy/paste damage when rows are added. */
    {
        int t;
        for (t = 0; t < g_firingrange_count +
                        (int)(sizeof(g_host_extra) / sizeof(g_host_extra[0])); ++t) {
            const ol_weapondef_t *d =
                (t < g_firingrange_count) ? &g_firingrange[t]
                                          : &g_host_extra[t - g_firingrange_count];
            int i, prev = 0x7fffffff;
            if (!d->name || !d->name[0]) { fails++; continue; }
            if (d->clip_size < 0 || d->fire_time_ms < 0 ||
                d->reload_ms < 0 || d->reload_empty_ms < 0 ||
                d->reload_add_ms < 0 || d->damage < 0) fails++;
            for (i = 0; i < OL_WEAPON_DAMAGE_TIERS; ++i) {
                if (d->damage_tiers[i] < 0) fails++;
                if (d->damage_tiers[i] == 0) continue;
                if (d->damage_tiers[i] > prev) fails++;   /* rising tier */
                prev = d->damage_tiers[i];
            }
        }
    }
    if (ol_weapondef_damage_for_hit(ol_weapondef_for_base(106), 600.0f, 1,
                                    OL_HITLOC_HEAD) != 54) fails++;
    /* custom2 slot 2 is the M9 (15 rounds / 90 ms), slot 3 the knife. */
    {
        const ol_weapondef_t *m9 = ol_weapondef_for_base(1158);
        const ol_weapondef_t *kn = ol_weapondef_for_base(317);
        if (!m9 || !kn) fails++;
        else {
            if (!(m9->clip_size == 15 && m9->fire_time_ms == 90 &&
                  m9->damage == 50)) fails++;
            if (ol_weapondef_damage_at_distance(m9, 300.0f, 1) != 45) fails++;
            if (ol_weapondef_damage_for_hit(m9, 300.0f, 1,
                                            OL_HITLOC_HEAD) != 63) fails++;
            if (!(kn->clip_size == 0 && kn->fire_time_ms == 800)) fails++;
        }
    }

    printf("[weapontest] %s (%d failures)\n", fails ? "FAIL" : "PASS", fails);
    return fails;
}
