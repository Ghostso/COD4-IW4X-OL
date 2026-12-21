#include "ol_game.h"
#include <stdio.h>
#include <string.h>
#include <windows.h>

#define OL_GAME_MAX_SPAWNS 64

/* Heap copy of the spawn table (VirtualAlloc): 1 KB of .bss saved. */
static float *g_spawn_xyz = NULL;
static float *g_spawn_yaw = NULL;
static int    g_spawn_cap = 0;
static int    g_spawn_n = 0;
static int ol_game_spawn_reserve(int count)
{
    if (count > OL_GAME_MAX_SPAWNS) count = OL_GAME_MAX_SPAWNS;
    if (count > g_spawn_cap) {
        float *xyz = (float *)VirtualAlloc(NULL, (SIZE_T)count * 3u * sizeof(float),
                                           MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        float *yaw = (float *)VirtualAlloc(NULL, (SIZE_T)count * sizeof(float),
                                           MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!xyz || !yaw) return 0;
        if (g_spawn_xyz) { memcpy(xyz, g_spawn_xyz, (SIZE_T)g_spawn_cap * 3u * sizeof(float)); }
        if (g_spawn_yaw) { memcpy(yaw, g_spawn_yaw, (SIZE_T)g_spawn_cap * sizeof(float)); }
        g_spawn_xyz = xyz;
        g_spawn_yaw = yaw;
        g_spawn_cap = count;
    }
    return 1;
}

void ol_game_set_spawns(const float *origins, const float *yaw_deg, int count)
{
    int i;
    if (!origins || count < 0) return;
    if (count > OL_GAME_MAX_SPAWNS) count = OL_GAME_MAX_SPAWNS;
    if (!ol_game_spawn_reserve(count)) return;
    g_spawn_n = count;
    for (i = 0; i < count; ++i) {
        g_spawn_xyz[i * 3 + 0] = origins[i * 3 + 0];
        g_spawn_xyz[i * 3 + 1] = origins[i * 3 + 1];
        g_spawn_xyz[i * 3 + 2] = origins[i * 3 + 2];
        g_spawn_yaw[i] = yaw_deg ? yaw_deg[i] : 0.0f;
    }
}

void ol_game_init(ol_game_t *g, uint32_t now_ms)
{
    if (!g) return;
    memset(g, 0, sizeof(*g));
    g->state = 0;                       /* warmup */
    g->start_ms = now_ms;
    g->now_ms = now_ms;
    g->respawn_delay_ms = 3000;
    g->time_limit_ms = 0;               /* no limit by default */
    g->intermission_ms = 5000;
    g->intermission_until_ms = 0;
    g->restart_ms = 0;
    g->game_over_at_ms = 0;
    g->round = 1;
    g->winner_team = -1;
    g->spawn_cursor = 0;
}

static void next_spawn(ol_game_t *g, ol_game_player_t *p)
{
    if (g_spawn_n > 0) {
        int s = g->spawn_cursor++ % g_spawn_n;
        p->origin[0] = g_spawn_xyz[s * 3 + 0];
        p->origin[1] = g_spawn_xyz[s * 3 + 1];
        p->origin[2] = g_spawn_xyz[s * 3 + 2];
        p->viewangles[1] = g_spawn_yaw[s];
    } else {
        p->origin[0] = 355.0f; p->origin[1] = 1371.0f; p->origin[2] = 32.0f;
        p->viewangles[1] = 0.0f;
    }
    p->velocity[0] = p->velocity[1] = p->velocity[2] = 0.0f;
    p->viewangles[0] = p->viewangles[2] = 0.0f;
    p->alive = 1;
    p->health = 100;
    p->respawn_at_ms = 0;
}

void ol_game_join(ol_game_t *g, int client, int team,
                  const float *origin, float yaw_deg)
{
    ol_game_player_t *p;
    if (!g || client < 0 || client >= OL_GAME_MAX_CLIENTS) return;
    p = &g->players[client];
    memset(p, 0, sizeof(*p));
    p->connected = 1;
    p->team = team;
    if (origin) {
        p->origin[0] = origin[0];
        p->origin[1] = origin[1];
        p->origin[2] = origin[2];
        p->viewangles[1] = yaw_deg;
        p->alive = 1;
        p->health = 100;
    } else {
        next_spawn(g, p);
    }
    if (g->state == 0) {                /* warmup -> active on first join */
        g->state = 1;
        g->elapsed_ms = 0;
        g->start_ms = g->now_ms;
    }
}

void ol_game_leave(ol_game_t *g, int client)
{
    if (!g || client < 0 || client >= OL_GAME_MAX_CLIENTS) return;
    memset(&g->players[client], 0, sizeof(g->players[client]));
}

void ol_game_set_now(ol_game_t *g, uint32_t now_ms)
{
    if (!g) return;
    if (now_ms >= g->now_ms) {
        if (g->state == 1 || g->state == 2)
            g->elapsed_ms += now_ms - g->now_ms;
        g->now_ms = now_ms;
    }
}

int ol_game_tick(ol_game_t *g, uint32_t now_ms, float *out_origins)
{
    int i, n = 0;
    if (!g) return 0;
    ol_game_set_now(g, now_ms);
    if (g->state == 1 && g->time_limit_ms > 0 &&
        g->elapsed_ms >= g->time_limit_ms) {
        g->state = 2;                       /* intermission */
        g->intermission_until_ms = now_ms + g->intermission_ms;
        printf("[game] round %d time limit reached\n", g->round);
        return 0;
    }
    if (g->state == 2) {
        if (now_ms < g->intermission_until_ms) return 0;
        g->round++;
        g->elapsed_ms = 0;
        g->winner_team = -1;
        for (i = 0; i < 4; ++i) g->team_score[i] = 0;
        for (i = 0; i < OL_GAME_MAX_CLIENTS; ++i) {
            ol_game_player_t *p = &g->players[i];
            if (!p->connected) continue;
            next_spawn(g, p);
            p->kills = 0;
            p->deaths = 0;
            if (out_origins) {
                out_origins[i * 3 + 0] = p->origin[0];
                out_origins[i * 3 + 1] = p->origin[1];
                out_origins[i * 3 + 2] = p->origin[2];
            }
            n++;
        }
        g->state = 1;
        printf("[game] round %d started\n", g->round);
        return n;
    }
    if (g->state == 3) {
        /* Optional new match after game over (restart_ms == 0 keeps it over). */
        if (g->restart_ms == 0 ||
            now_ms < g->game_over_at_ms + g->restart_ms) return 0;
        g->state = 1;
        g->round = 1;
        g->elapsed_ms = 0;
        g->start_ms = now_ms;
        g->winner_team = -1;
        g->game_over_at_ms = 0;
        for (i = 0; i < 4; ++i) g->team_score[i] = 0;
        for (i = 0; i < OL_GAME_MAX_CLIENTS; ++i) {
            ol_game_player_t *p = &g->players[i];
            if (!p->connected) continue;
            next_spawn(g, p);
            p->kills = 0;
            p->deaths = 0;
            if (out_origins) {
                out_origins[i * 3 + 0] = p->origin[0];
                out_origins[i * 3 + 1] = p->origin[1];
                out_origins[i * 3 + 2] = p->origin[2];
            }
            n++;
        }
        printf("[game] match restarted (round 1)\n");
        return n;
    }
    if (g->state != 1) return 0;
    for (i = 0; i < OL_GAME_MAX_CLIENTS; ++i) {
        ol_game_player_t *p = &g->players[i];
        if (!p->connected || p->alive) continue;
        if (p->respawn_at_ms && now_ms >= p->respawn_at_ms) {
            next_spawn(g, p);
            if (out_origins) {
                out_origins[i * 3 + 0] = p->origin[0];
                out_origins[i * 3 + 1] = p->origin[1];
                out_origins[i * 3 + 2] = p->origin[2];
            }
            n++;
        }
    }
    return n;
}

int ol_game_damage(ol_game_t *g, int client, int damage, int attacker)
{
    ol_game_player_t *p;
    if (!g || client < 0 || client >= OL_GAME_MAX_CLIENTS) return 0;
    p = &g->players[client];
    if (!p->connected || !p->alive || damage <= 0) return 0;
    p->health -= damage;
    if (p->health > 0) return 0;
    p->health = 0;
    p->alive = 0;
    p->deaths++;
    p->velocity[0] = p->velocity[1] = p->velocity[2] = 0.0f;
    p->respawn_at_ms = g->now_ms + g->respawn_delay_ms;
    if (attacker >= 0 && attacker < OL_GAME_MAX_CLIENTS &&
        attacker != client && g->players[attacker].connected) {
        int atk_team = g->players[attacker].team;
        int vic_team = p->team;
        /* Reference codol_mode_player_killed: only a valid team killing an
         * opponent scores (no friendly-fire points, no -1 alias via & 3). */
        if (atk_team >= 0 && atk_team < 4 && atk_team != vic_team) {
            g->players[attacker].kills++;
            g->team_score[atk_team]++;
            if (g->score_limit > 0 &&
                g->team_score[atk_team] >= g->score_limit) {
                g->state = 3;                    /* game over */
                g->winner_team = atk_team;
                g->game_over_at_ms = g->now_ms;
                printf("[game] score limit reached: team %d wins\n",
                       g->winner_team);
            }
        }
    }
    return 1;
}
