/* Authoritative hitscan resolution for host players.
 *
 * The engine has no server-side ballistics usable standalone (CG bullet code is
 * client-only); the host resolves shots itself: ray vs per-player AABB, blocked
 * by the engine CM trace distance passed in by the caller, then the reference
 * damage pipeline (ol_combat).  Runs on the main thread because the CM trace it
 * depends on needs engine TLS.
 */
#ifndef OL_FIRE_H
#define OL_FIRE_H

#include "ol_game.h"
#include "ol_weapondefs.h"

typedef struct {
    int   target;        /* client index, -1 = no hit */
    float distance;      /* eye -> hit */
    int   hitloc;        /* OL_HITLOC_* */
    float hitpos[3];
} ol_fire_hit_t;

/* Vertical AABB zones relative to the target origin (player is 72 tall). */
int ol_fire_hitloc_for_height(float rel_z);

/* wall_distance: CM trace distance (eye->world hit; use a huge value when the
 * shot reaches the sky).  Returns 1 when a player was hit (result filled). */
int ol_fire_resolve(ol_game_t *g, int attacker, const float eye[3],
                    const float dir[3], float max_distance, float wall_distance,
                    ol_fire_hit_t *out);

int ol_fire_selftest(void);

#endif
