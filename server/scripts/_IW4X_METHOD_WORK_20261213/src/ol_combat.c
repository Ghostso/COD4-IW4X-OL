#include "ol_combat.h"
#include <math.h>
#include <string.h>

void ol_damage_policy_default(ol_damage_policy_t *policy)
{
    if (!policy) return;
    memset(policy, 0, sizeof(*policy));
    policy->penetration_depth = 0.0f;
    policy->armor_scale = 1.0f;
    policy->shield_scale = 0.0f;
    policy->allow_shield = 1;
}

int ol_damage_apply(ol_game_t *g, int client, int attacker,
                    const ol_weapondef_t *weapon, float distance, int hitloc,
                    const ol_damage_policy_t *policy, ol_damage_result_t *result)
{
    ol_damage_policy_t local;
    ol_game_player_t *target;
    int damage;

    if (!g || !weapon || !result) return 1;
    if (client < 0 || client >= OL_GAME_MAX_CLIENTS) return 1;
    if (!policy) { ol_damage_policy_default(&local); policy = &local; }

    target = &g->players[client];
    memset(result, 0, sizeof(*result));
    result->hitloc = hitloc;
    result->target_health_before = target->health;
    result->damageable = target->connected && target->alive && target->health > 0;
    if (!result->damageable) {
        result->target_health_after = target->health;
        return 0;
    }

    if (hitloc == OL_HITLOC_SHIELD && policy->allow_shield &&
        policy->shield_scale <= 0.0f) {
        result->blocked_by_shield = 1;
        result->target_health_after = target->health;
        return 0;
    }

    damage = ol_weapondef_damage_for_hit(weapon, distance, 1, hitloc);
    if (damage < 1) damage = 1;
    if (policy->armor_scale > 0.0f && policy->armor_scale < 1.0f)
        damage = (int)floorf((float)damage * policy->armor_scale + 0.5f);
    if (damage < 1) damage = 1;
    result->damage = damage;

    /* ol_game_damage applies health, clamps at 0, schedules respawn and
     * credits the attacker. */
    result->killed = ol_game_damage(g, client, damage, attacker);
    result->target_health_after = target->health;
    return 0;
}

int ol_combat_selftest(void)
{
    int fails = 0;
    static ol_game_t g;
    ol_damage_result_t r;
    const ol_weapondef_t *ak = ol_weapondef_for_base(106);

    if (!ak) return 1;

    ol_game_init(&g, 0);
    ol_game_join(&g, 0, 0, NULL, 0.0f);          /* spawn 355,1371,0 */
    ol_game_join(&g, 1, 1, NULL, 0.0f);

    /* torso at 600: 45 damage */
    if (ol_damage_apply(&g, 0, 1, ak, 600.0f, OL_HITLOC_TORSO_UPPER, NULL, &r) != 0) fails++;
    if (!(r.damage == 45 && r.target_health_after == 55 && !r.killed)) fails++;

    /* head at 600: 45*1.2+0.5 -> 54 */
    if (ol_damage_apply(&g, 0, 1, ak, 600.0f, OL_HITLOC_HEAD, NULL, &r) != 0) fails++;
    if (!(r.damage == 54 && r.target_health_after == 1)) fails++;

    /* armor scale 0.5: 54 -> 27 */
    {
        ol_damage_policy_t pol;
        ol_damage_policy_default(&pol);
        pol.armor_scale = 0.5f;
        ol_game_init(&g, 0);
        ol_game_join(&g, 0, 0, NULL, 0.0f);
        ol_game_join(&g, 1, 1, NULL, 0.0f);
        if (ol_damage_apply(&g, 0, 1, ak, 600.0f, OL_HITLOC_HEAD, &pol, &r) != 0) fails++;
        if (!(r.damage == 27 && r.target_health_after == 73)) fails++;
    }

    /* shield blocked */
    {
        ol_game_init(&g, 0);
        ol_game_join(&g, 0, 0, NULL, 0.0f);
        if (ol_damage_apply(&g, 0, -1, ak, 600.0f, OL_HITLOC_SHIELD, NULL, &r) != 0) fails++;
        if (!(r.blocked_by_shield && r.damage == 0 && r.target_health_after == 100)) fails++;
    }

    /* overkill clamps to 0 and schedules respawn */
    {
        ol_game_init(&g, 0);
        ol_game_join(&g, 0, 0, NULL, 0.0f);
        ol_game_join(&g, 1, 1, NULL, 0.0f);
        g.players[0].health = 10;
        if (ol_damage_apply(&g, 0, 1, ak, 100.0f, OL_HITLOC_TORSO_UPPER, NULL, &r) != 0) fails++;
        if (!(r.killed && r.target_health_after == 0 && !g.players[0].alive)) fails++;
        if (!(g.players[0].deaths == 1 && g.players[1].kills == 1)) fails++;
        if (!(g.players[0].respawn_at_ms == g.now_ms + g.respawn_delay_ms)) fails++;
    }

    printf("[combattest] %s (%d failures)\n", fails ? "FAIL" : "PASS", fails);
    return fails;
}
