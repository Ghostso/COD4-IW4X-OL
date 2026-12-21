/* Host-side weapon/equipment state machine for the CODOL dedicated server.
 *
 * Ported from the frozen reference implementation
 * CODOL_SERVER_319_20261021/src/battle/equipment.c (itself a port of the
 * three-party _Equipment).  Rules must stay identical: fire = buttons bit0
 * with millisecond cooldown, semi-auto edge detect, two-phase reload with
 * events 0x19/0x1A, fire event 0x24, weapon switching by usercmd.weapon
 * (stock base index).
 */
#ifndef OL_EQUIP_H
#define OL_EQUIP_H

#include <stdint.h>

#define OL_BTN_FIRE   0x1u
#define OL_BTN_SPRINT 0x2u
#define OL_BTN_RELOAD 0x10u
#define OL_BTN_JUMP   0x400u   /* engine PM_CheckJump gate (pm+8 & 0x400) */
#define OL_BTN_ADS    0x800u

typedef struct {
    int weapon, base_index, ammo_key;
    int capacity, clip, reserve;
    int fire_ms, ads_per_sec;
    int semi;
    int reload_ms, empty_reload_ms, reload_add_ms, empty_reload_add_ms;
} ol_equip_slot_t;

typedef struct {
    ol_equip_slot_t slots[4];
    int slot_count;
    int selected_slot;
    int weapon_time;      /* fire/reload cooldown ms */
    int weapon_delay;     /* reload transfer point ms */
    int weapon_state;     /* 6 fire, 8 reload, 0 idle */
    int backpack;
    int event_sequence;
    uint8_t events[4];
    uint16_t event_weapons[4];
    uint32_t previous_buttons;
    int reload_transfer;
    int current_weapon;
} ol_equip_t;

typedef struct {
    uint32_t time;
    uint32_t buttons;
    uint16_t weapon;
} ol_equip_cmd_t;

void ol_equip_init(ol_equip_t *e);
/* Refill every slot's clip/reserve (respawn) without changing the chosen
 * backpack or selected slot. */
void ol_equip_refill(ol_equip_t *e);
int  ol_equip_select_backpack(ol_equip_t *e, const char *command);
int  ol_equip_step(ol_equip_t *e, const ol_equip_cmd_t *c, int elapsed_ms);
int  ol_equip_selftest(void);

#endif
