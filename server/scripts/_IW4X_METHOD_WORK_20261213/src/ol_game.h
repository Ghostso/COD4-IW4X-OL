/* Host-side gametype state for the CODOL dedicated server.
 *
 * The engine build has no gametype / G_RunFrame (GSC is compile-only and
 * SV_Frame state 3 is only the snapshot skeleton), so the authoritative match
 * rules live in the host.  This module is engine-independent: it tracks the
 * match clock, per-client player state (position/velocity/view/health), spawn
 * and respawn scheduling, and damage bookkeeping.  The caller (ol_probe.c)
 * feeds it decoded usercmds, engine PMove results and CM trace hits.
 */
#ifndef OL_GAME_H
#define OL_GAME_H

#include <stdint.h>

#define OL_GAME_MAX_CLIENTS 8

typedef struct {
    int      connected;
    int      alive;
    int      team;
    int      health;
    int      weapon;
    int      kills;
    int      deaths;
    float    origin[3];
    float    velocity[3];
    float    viewangles[3];   /* degrees: pitch, yaw, roll */
    uint32_t last_cmd_time;
    uint32_t respawn_at_ms;   /* absolute; 0 = ready */
} ol_game_player_t;

typedef struct {
    int      state;           /* 0 warmup, 1 active, 2 intermission, 3 game over */
    uint32_t start_ms;        /* first tick wall clock */
    uint32_t now_ms;
    uint32_t elapsed_ms;
    uint32_t respawn_delay_ms;
    uint32_t time_limit_ms;   /* 0 = no limit; round ends when elapsed reaches it */
    uint32_t intermission_ms; /* pause between rounds (default 5000) */
    uint32_t intermission_until_ms;
    uint32_t restart_ms;      /* game over -> new match delay; 0 = stay over */
    uint32_t game_over_at_ms; /* when state became 3 */
    int      round;
    int      score_limit;
    int      winner_team;
    int      team_score[4];
    int      spawn_cursor;
    ol_game_player_t players[OL_GAME_MAX_CLIENTS];
} ol_game_t;

/* spawn point table is owned by ol_probe.c (parsed from the map entity lump) */
void ol_game_set_spawns(const float *origins, const float *yaw_deg, int count);
void ol_game_init(ol_game_t *g, uint32_t now_ms);
void ol_game_join(ol_game_t *g, int client, int team,
                  const float *origin, float yaw_deg);
void ol_game_leave(ol_game_t *g, int client);
void ol_game_set_now(ol_game_t *g, uint32_t now_ms);
/* Respawns clients whose timer expired; returns number respawned and copies
 * each new spawn origin through out_origin[client*3..]. */
int  ol_game_tick(ol_game_t *g, uint32_t now_ms, float *out_origins);
/* Returns 1 when the hit killed the player (respawn scheduled). */
int  ol_game_damage(ol_game_t *g, int client, int damage, int attacker);

#endif
