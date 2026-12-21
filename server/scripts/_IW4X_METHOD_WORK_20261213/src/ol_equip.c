#include "ol_equip.h"
#include <stdio.h>
#include <string.h>

static int g_equip_fails = 0;
#define CK(cond) do { if (!(cond)) { printf("[equiptest] FAIL at line %d\n", __LINE__); g_equip_fails++; } } while (0)

static void slot_init(ol_equip_slot_t *s, int weapon, int base, int ammo,
                      int capacity, int fire_ms, int ads)
{
    memset(s, 0, sizeof(*s));
    s->weapon = weapon;
    s->base_index = base;
    s->ammo_key = ammo;
    s->capacity = capacity;
    s->clip = capacity;
    s->reserve = capacity * 3;
    s->fire_ms = fire_ms;
    s->ads_per_sec = ads;
    s->semi = (base == 1158 || base == 309);
    if (base == 309) {
        s->reload_ms = 2200;
        s->empty_reload_ms = 2799;
    } else if (base == 106) {
        s->reload_ms = 2304;
        s->empty_reload_ms = 2500;
    } else {
        s->reload_ms = (base == 1157) ? 2000 : ((base == 1158) ? 1799 : 2029);
        s->empty_reload_ms = (base == 1157) ? 2609 : ((base == 1158) ? 2000 : 2799);
    }
    s->reload_add_ms = (base == 1157) ? 1299 : ((base == 1158) ? 1350 : 1399);
    s->empty_reload_add_ms = 1399;
}

static void add_event(ol_equip_t *e, uint8_t etype, uint16_t parameter)
{
    int i = e->event_sequence & 3;
    e->events[i] = etype;
    e->event_weapons[i] = parameter;
    e->event_sequence = (e->event_sequence + 1) & 0xFF;
}

void ol_equip_init(ol_equip_t *e)
{
    memset(e, 0, sizeof(*e));
    e->slot_count = 2;
    e->selected_slot = 0;
    e->backpack = 1;
    e->current_weapon = 309;
    slot_init(&e->slots[0], 309, 309, 309, 6, 192, 4);   /* csg12sscny_mp */
    slot_init(&e->slots[1], 106, 106, 106, 30, 96, 4);   /* ak47ssblack_mp */
}

/* Respawn: refill ammo and clear transient weapon state, preserving the
 * backpack choice and selected slot (real COD refills the loadout). */
void ol_equip_refill(ol_equip_t *e)
{
    int i;
    if (!e) return;
    for (i = 0; i < e->slot_count; ++i) {
        ol_equip_slot_t *s = &e->slots[i];
        s->clip = s->capacity;
        s->reserve = s->capacity * 3;
    }
    e->weapon_time = 0;
    e->weapon_delay = 0;
    e->weapon_state = 0;
    e->reload_transfer = 0;
    e->previous_buttons = 0;
    e->current_weapon = e->slots[e->selected_slot < 0 ? 0 : e->selected_slot].weapon;
}

int ol_equip_select_backpack(ol_equip_t *e, const char *command)
{
    char w[4][32];
    int n = 0, i = 0, j = 0;
    const char *p = command;
    memset(w, 0, sizeof(w));
    if (!p) return 0;
    while (*p && n < 4) {
        if (*p == ' ' || *p == '\t') {
            if (j > 0) { n++; j = 0; }
            p++;
            continue;
        }
        if (j < 31) w[n][j++] = *p;
        p++;
    }
    if (j > 0) n++;
    if (n != 4) return 0;
    if (strcmp(w[0], "mr") != 0 || strcmp(w[1], "1") != 0 || strcmp(w[2], "1") != 0) return 0;
    i = 0;
    if (strcmp(w[3], "custom1") == 0) i = 1;
    else if (strcmp(w[3], "custom2") == 0) i = 2;
    if (i == 0) return 0;
    if (i == e->backpack) return 1;

    e->backpack = i;
    e->current_weapon = (i == 2) ? 1157 : 309;
    e->selected_slot = 0;
    e->weapon_time = e->weapon_delay = e->weapon_state = 0;
    e->reload_transfer = 0;
    if (i == 2) {
        e->slot_count = 3;
        slot_init(&e->slots[0], 1157, 1157, 1112, 36, 59, 5);
        slot_init(&e->slots[1], 1158, 1158, 646, 15, 90, 8);
        slot_init(&e->slots[2], 317, 317, 317, 0, 800, 0);
    } else {
        e->slot_count = 2;
        slot_init(&e->slots[0], 309, 309, 309, 6, 192, 4);
        slot_init(&e->slots[1], 106, 106, 106, 30, 96, 4);
    }
    return 1;
}

int ol_equip_step(ol_equip_t *e, const ol_equip_cmd_t *c, int elapsed_ms)
{
    int i;
    ol_equip_slot_t *sel;
    int fired = 0, reload_pressed;

    if (!e || !c) return 0;

    if (c->weapon >= 1 && c->weapon <= 2047) {
        int known = 0;
        for (i = 0; i < e->slot_count; i++)
            if (e->slots[i].base_index == (int)c->weapon ||
                e->slots[i].weapon == (int)c->weapon) { known = 1; break; }
        if (known) e->current_weapon = (int)c->weapon;
        for (i = 0; i < e->slot_count; i++) {
            if ((e->slots[i].base_index == (int)c->weapon ||
                 e->slots[i].weapon == (int)c->weapon) && i != e->selected_slot) {
                e->selected_slot = i;
                e->weapon_time = e->weapon_delay = e->weapon_state = 0;
                e->reload_transfer = 0;
                break;
            }
        }
    }

    e->weapon_time -= elapsed_ms;
    if (e->weapon_time < 0) e->weapon_time = 0;
    e->weapon_delay -= elapsed_ms;
    if (e->weapon_delay < 0) e->weapon_delay = 0;

    if (e->reload_transfer && e->weapon_delay == 0) {
        sel = &e->slots[e->selected_slot];
        {
            int amount = sel->capacity - sel->clip;
            if (amount > sel->reserve) amount = sel->reserve;
            sel->clip += amount;
            sel->reserve -= amount;
        }
        e->reload_transfer = 0;
    }
    if (e->weapon_time == 0) e->weapon_state = 0;

    sel = &e->slots[e->selected_slot];
    reload_pressed = (c->buttons & OL_BTN_RELOAD) != 0;
    if (e->weapon_time == 0 && sel->capacity > 0 && sel->clip < sel->capacity &&
        sel->reserve > 0 && (reload_pressed || sel->clip == 0)) {
        int empty = (sel->clip == 0);
        e->weapon_time = empty ? sel->empty_reload_ms : sel->reload_ms;
        e->weapon_delay = empty ? sel->empty_reload_add_ms : sel->reload_add_ms;
        e->weapon_state = 8;
        e->reload_transfer = 1;
        add_event(e, empty ? 0x1A : 0x19, 0);
    }

    if ((c->buttons & OL_BTN_FIRE) && e->weapon_time == 0 && sel->clip > 0 &&
        (!sel->semi || (e->previous_buttons & OL_BTN_FIRE) == 0)) {
        sel->clip -= 1;
        e->weapon_time = sel->fire_ms;
        e->weapon_state = 6;
        add_event(e, 0x24, (uint16_t)sel->weapon);
        fired = 1;
    }

    e->previous_buttons = c->buttons;
    return fired;
}

/* ---- self test: mirrors tests/test_equipment.c ---- */
int ol_equip_selftest(void)
{
    ol_equip_t e;
    ol_equip_cmd_t c;
    g_equip_fails = 0;

    ol_equip_init(&e);
    CK(e.slot_count == 2);
    CK(e.slots[0].weapon == 309 && e.slots[0].base_index == 309);
    CK(e.slots[0].clip == 6 && e.slots[0].reserve == 18);
    CK(e.slots[1].weapon == 106 && e.slots[1].base_index == 106);
    CK(e.slots[0].semi);

    memset(&c, 0, sizeof(c));
    c.time = 1000; c.buttons = OL_BTN_FIRE; c.weapon = 309;
    CK(ol_equip_step(&e, &c, 0) == 1);
    CK(e.slots[0].clip == 5);
    CK(e.weapon_state == 6);
    CK(e.weapon_time == e.slots[0].fire_ms);
    CK(e.events[(e.event_sequence + 3) & 3] == 0x24);

    c.time = 1010;
    CK(ol_equip_step(&e, &c, 0) == 0);
    CK(e.slots[0].clip == 5);

    c.time = 1080; c.buttons = 0;
    ol_equip_step(&e, &c, e.slots[0].fire_ms);
    c.buttons = OL_BTN_FIRE;
    CK(ol_equip_step(&e, &c, 0) == 1);
    CK(e.slots[0].clip == 4);

    memset(&c, 0, sizeof(c));
    c.time = 1100; c.weapon = 309; c.buttons = 0;
    ol_equip_step(&e, &c, e.slots[0].fire_ms);
    c.buttons = OL_BTN_RELOAD;
    CK(ol_equip_step(&e, &c, 0) == 0);
    CK(e.weapon_state == 8);
    CK(e.reload_transfer == 1);
    CK(e.weapon_time == e.slots[0].reload_ms);

    c.buttons = 0;
    ol_equip_step(&e, &c, e.slots[0].reload_add_ms);
    CK(e.slots[0].clip == 6);
    CK(e.slots[0].reserve == 16);

    CK(ol_equip_select_backpack(&e, "mr 1 1 custom2") == 1);
    CK(e.slot_count == 3);
    CK(e.slots[0].weapon == 1157 && e.slots[1].weapon == 1158 && e.slots[2].weapon == 317);
    CK(e.slots[1].semi == 1 && e.slots[0].semi == 0);
    CK(!ol_equip_select_backpack(&e, "mr 1 1 custom9"));

    memset(&c, 0, sizeof(c));
    c.time = 2000; c.weapon = 1158;
    ol_equip_step(&e, &c, 0);
    CK(e.selected_slot == 1);
    {
        int clip0 = e.slots[1].clip;
        c.time = 2100; c.buttons = OL_BTN_FIRE;
        CK(ol_equip_step(&e, &c, e.slots[1].fire_ms) == 1);
        CK(e.slots[1].clip == clip0 - 1);
        c.time = 2200;
        CK(ol_equip_step(&e, &c, e.slots[1].fire_ms) == 0);
        CK(e.slots[1].clip == clip0 - 1);
        c.time = 2300; c.buttons = 0;
        ol_equip_step(&e, &c, e.slots[1].fire_ms);
        c.time = 2400; c.buttons = OL_BTN_FIRE;
        CK(ol_equip_step(&e, &c, e.slots[1].fire_ms) == 1);
    }

    ol_equip_init(&e);
    e.slots[0].clip = 0;
    memset(&c, 0, sizeof(c));
    c.time = 3000; c.weapon = 309;
    ol_equip_step(&e, &c, 0);
    CK(e.weapon_state == 8);
    CK(e.weapon_time == e.slots[0].empty_reload_ms);
    CK(e.events[(e.event_sequence + 3) & 3] == 0x1A);

    printf("[equiptest] %s (%d failures)\n", g_equip_fails ? "FAIL" : "PASS", g_equip_fails);
    return g_equip_fails;
}
