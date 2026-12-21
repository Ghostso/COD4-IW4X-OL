#include "ol_fire.h"
#include <math.h>
#include <stdio.h>

#define OL_PLAYER_HALF 15.0f
#define OL_PLAYER_HEIGHT 72.0f
#define OL_HEAD_MIN 64.0f
#define OL_TORSO_MIN 32.0f

int ol_fire_hitloc_for_height(float rel_z)
{
    if (rel_z > OL_HEAD_MIN) return OL_HITLOC_HEAD;
    if (rel_z > OL_TORSO_MIN) return OL_HITLOC_TORSO_UPPER;
    return OL_HITLOC_RIGHT_LEG_UPPER;
}

/* Ray vs AABB slab test; returns 1 on hit and stores the entry distance. */
static int ray_aabb(const float eye[3], const float dir[3],
                    const float mins[3], const float maxs[3], float *tout)
{
    float tmin = 0.0f;
    float tmax = 1e30f;
    int i;
    for (i = 0; i < 3; ++i) {
        if (fabsf(dir[i]) < 1e-8f) {
            if (eye[i] < mins[i] || eye[i] > maxs[i]) return 0;
        } else {
            float inv = 1.0f / dir[i];
            float t1 = (mins[i] - eye[i]) * inv;
            float t2 = (maxs[i] - eye[i]) * inv;
            if (t1 > t2) { float tmp = t1; t1 = t2; t2 = tmp; }
            if (t1 > tmin) tmin = t1;
            if (t2 < tmax) tmax = t2;
            if (tmin > tmax) return 0;
        }
    }
    if (tmax < 0.0f) return 0;
    *tout = tmin;
    return 1;
}

int ol_fire_resolve(ol_game_t *g, int attacker, const float eye[3],
                    const float dir[3], float max_distance, float wall_distance,
                    ol_fire_hit_t *out)
{
    int i;
    float best = 1e30f;
    int bestc = -1;
    if (!g || !eye || !dir || !out) return 0;
    out->target = -1;
    out->distance = 0.0f;
    out->hitloc = OL_HITLOC_NONE;
    out->hitpos[0] = out->hitpos[1] = out->hitpos[2] = 0.0f;

    for (i = 0; i < OL_GAME_MAX_CLIENTS; ++i) {
        const ol_game_player_t *p = &g->players[i];
        float mins[3], maxs[3], t;
        if (i == attacker || !p->connected || !p->alive) continue;
        mins[0] = p->origin[0] - OL_PLAYER_HALF;
        mins[1] = p->origin[1] - OL_PLAYER_HALF;
        mins[2] = p->origin[2];
        maxs[0] = p->origin[0] + OL_PLAYER_HALF;
        maxs[1] = p->origin[1] + OL_PLAYER_HALF;
        maxs[2] = p->origin[2] + OL_PLAYER_HEIGHT;
        if (!ray_aabb(eye, dir, mins, maxs, &t)) continue;
        if (t < 0.0f) t = 0.0f;
        if (t > max_distance) continue;
        if (t > wall_distance) continue;      /* world geometry blocks it */
        if (t < best) { best = t; bestc = i; }
    }
    if (bestc < 0) return 0;
    out->target = bestc;
    out->distance = best;
    out->hitpos[0] = eye[0] + dir[0] * best;
    out->hitpos[1] = eye[1] + dir[1] * best;
    out->hitpos[2] = eye[2] + dir[2] * best;
    out->hitloc = ol_fire_hitloc_for_height(out->hitpos[2] - g->players[bestc].origin[2]);
    return 1;
}

int ol_fire_selftest(void)
{
    int fails = 0;
    static ol_game_t g;
    ol_fire_hit_t hit;
    float eye[3] = { 355.0f, 1371.0f, 92.0f };
    float dir[3] = { 1.0f, 0.0f, 0.0f };

    ol_game_init(&g, 0);
    ol_game_join(&g, 0, 0, NULL, 0.0f);
    {
        float o[3] = { 600.0f, 1371.0f, 32.0f };
        ol_game_join(&g, 1, 1, o, 0.0f);
    }

    /* clear line, wall beyond target */
    if (!ol_fire_resolve(&g, 0, eye, dir, 8192.0f, 633.0f, &hit)) fails++;
    if (!(hit.target == 1 && fabsf(hit.distance - 230.0f) < 1.0f)) fails++;
    if (hit.hitloc != OL_HITLOC_TORSO_UPPER) {
        printf("[firetest] hitloc=%d (want %d)\n", hit.hitloc, OL_HITLOC_TORSO_UPPER);
        fails++;
    }

    /* wall in front of the target blocks */
    if (ol_fire_resolve(&g, 0, eye, dir, 8192.0f, 100.0f, &hit)) fails++;

    /* beyond max distance */
    if (ol_fire_resolve(&g, 0, eye, dir, 100.0f, 8192.0f, &hit)) fails++;

    /* hit loc bands */
    if (ol_fire_hitloc_for_height(10.0f) != OL_HITLOC_RIGHT_LEG_UPPER) fails++;
    if (ol_fire_hitloc_for_height(50.0f) != OL_HITLOC_TORSO_UPPER) fails++;
    if (ol_fire_hitloc_for_height(70.0f) != OL_HITLOC_HEAD) fails++;

    /* dead target skipped */
    g.players[1].alive = 0;
    if (ol_fire_resolve(&g, 0, eye, dir, 8192.0f, 8192.0f, &hit)) fails++;

    printf("[firetest] %s (%d failures)\n", fails ? "FAIL" : "PASS", fails);
    return fails;
}
