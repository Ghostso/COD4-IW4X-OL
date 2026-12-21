/* Damage application pipeline for host players.
 *
 * Ported from the frozen reference CODOL_SERVER_319_20261021/src/world/combat.c:
 * damageable test, shield block, min-1 damage clamp, optional armor scaling with
 * round-half-up, health floor 0, kill when health hits 0.  Kill bookkeeping
 * (respawn scheduling, deaths/kills/team score) stays in ol_game_damage.
 */
#ifndef OL_COMBAT_H
#define OL_COMBAT_H

#include "ol_game.h"
#include "ol_weapondefs.h"

typedef struct {
    float penetration_depth;
    float armor_scale;
    float shield_scale;
    int   allow_shield;
} ol_damage_policy_t;

typedef struct {
    int hitloc;
    int damageable;
    int blocked_by_shield;
    int damage;
    int target_health_before;
    int target_health_after;
    int killed;
} ol_damage_result_t;

void ol_damage_policy_default(ol_damage_policy_t *policy);
/* Returns 0 on success, nonzero on invalid args. */
int ol_damage_apply(ol_game_t *g, int client, int attacker,
                    const ol_weapondef_t *weapon, float distance, int hitloc,
                    const ol_damage_policy_t *policy, ol_damage_result_t *result);
int ol_combat_selftest(void);

#endif
