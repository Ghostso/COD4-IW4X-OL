/* Weapon definitions with the game's sparse six-tier damage curve.
 *
 * Ported verbatim from the frozen reference
 * CODOL_SERVER_319_20261021/src/battle/weapondefs.c + include/codol_weapondefs.h.
 * The firingrange table (ol_weapondefs_firingrange.inc) is copied byte-for-byte
 * from the reference include (zone-verified offsets 0xE68 stream / 0xD10-tier).
 * The host_extra table adds the three loadout weapons used by our equipment
 * module (values from fixtures/common_mp_weapondefs_20261023.json).
 */
#ifndef OL_WEAPONDEFS_H
#define OL_WEAPONDEFS_H

#define OL_WEAPON_DAMAGE_TIERS 6
#define OL_HITLOC_COUNT 20

typedef struct {
    const char *name;
    int clip_size;
    int fire_time_ms;
    int reload_ms;
    int reload_empty_ms;
    int reload_add_ms;
    int damage;
    int player_damage;
    int min_damage;
    int min_player_damage;
    float max_damage_range;
    float min_damage_range;
    float move_speed_scale;
    float ads_move_speed_scale;
    float sprint_duration_scale;
    float location_damage_multipliers[OL_HITLOC_COUNT];
    int damage_tiers[OL_WEAPON_DAMAGE_TIERS];
    float damage_ranges[OL_WEAPON_DAMAGE_TIERS];
} ol_weapondef_t;

/* hitloc_mapping entries 0..18 (3.19 StringTable) */
enum {
    OL_HITLOC_NONE = 0,
    OL_HITLOC_HELMET = 1,
    OL_HITLOC_HEAD = 2,
    OL_HITLOC_NECK = 3,
    OL_HITLOC_TORSO_UPPER = 4,
    OL_HITLOC_TORSO_LOWER = 5,
    OL_HITLOC_RIGHT_ARM_UPPER = 6,
    OL_HITLOC_LEFT_ARM_UPPER = 7,
    OL_HITLOC_RIGHT_ARM_LOWER = 8,
    OL_HITLOC_LEFT_ARM_LOWER = 9,
    OL_HITLOC_RIGHT_HAND = 10,
    OL_HITLOC_LEFT_HAND = 11,
    OL_HITLOC_RIGHT_LEG_UPPER = 12,
    OL_HITLOC_LEFT_LEG_UPPER = 13,
    OL_HITLOC_RIGHT_LEG_LOWER = 14,
    OL_HITLOC_LEFT_LEG_LOWER = 15,
    OL_HITLOC_RIGHT_FOOT = 16,
    OL_HITLOC_LEFT_FOOT = 17,
    OL_HITLOC_GUN = 18,
    OL_HITLOC_SHIELD = 19
};

const ol_weapondef_t *ol_weapondef_find(const char *name);
/* Stock weapon index (usercmd.weapon) -> weapondef; NULL when unknown. */
const ol_weapondef_t *ol_weapondef_for_base(int base);
int ol_weapondef_damage_at_distance(const ol_weapondef_t *def, float distance,
                                    int player_damage);
int ol_weapondef_damage_for_hit(const ol_weapondef_t *def, float distance,
                                int player_damage, int hitloc);
int ol_weapondef_selftest(void);

#endif
