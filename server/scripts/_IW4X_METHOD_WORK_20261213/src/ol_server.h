/* Host server orchestrator: glue between decoded usercmds, the equipment state
 * machine, the gametype player table and (externally, because it needs engine
 * TLS) PMoveSingle + CM trace.  Engine-free and offline-testable.
 */
#ifndef OL_SERVER_H
#define OL_SERVER_H

#include "ol_game.h"
#include "ol_equip.h"
#include "ol_usercmd.h"
#include "ol_weapondefs.h"
#include "ol_fire.h"

#define OL_SERVER_MAX_CLIENTS 8

typedef struct {
    int      connected;
    ol_equip_t equip;
    uint32_t last_cmd_time;
    int      has_cmd_time;
    float    origin[3];
    float    velocity[3];
    float    viewangles[3];   /* degrees */
    int      aiming;          /* ADS button held */
    float    aim_fraction;    /* 0..1, reference CODOL_ADS_PER_SEC = 4/s */
    int      stance;          /* 0 stand, 2 crouch, 3 prone (host-side) */
    uint32_t prev_buttons;    /* edge detection for stance toggles */
    uint32_t stance_time;
    int      has_stance_time;
} ol_client_t;

typedef struct {
    ol_game_t    game;
    ol_client_t  clients[OL_SERVER_MAX_CLIENTS];
    uint32_t     now_ms;
} ol_server_t;

void ol_server_init(ol_server_t *s, uint32_t now_ms);
void ol_server_set_now(ol_server_t *s, uint32_t now_ms);
void ol_server_join(ol_server_t *s, int client, int team,
                    const float *origin, float yaw_deg);
void ol_server_leave(ol_server_t *s, int client);

/* Respawn side effects: refill the loadout and clear transient weapon state.
 * The caller owns player position/health (ol_game_tick). */
void ol_server_respawn(ol_server_t *s, int client);

/* Feed one decoded usercmd.  Dedups by cmd time, clamps the tick delta to
 * 0..200 ms, advances the equipment state machine and updates the client's
 * authoritative angles.  Returns 1 when a shot was fired (caller then resolves
 * the hitscan via ol_server_fire); update health/ammo in the caller. */
int ol_server_step_cmd(ol_server_t *s, int client, const ol_ucmd_t *cmd);

/* Copy a PMoveSingle result back into the server player (main-thread caller). */
void ol_server_update_ps(ol_server_t *s, int client,
                         const float origin[3], const float velocity[3],
                         const float viewangles[3]);

/* Resolve a fired shot against the world + players.  wall_distance is the CM
 * trace distance from the eye along the view direction.  Returns 1 when a
 * player was hit; damage is applied and kill bookkeeping runs. */
int ol_server_fire(ol_server_t *s, int client, float wall_distance,
                   ol_fire_hit_t *out_hit);

int ol_server_selftest(void);

#endif
