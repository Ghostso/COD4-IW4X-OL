#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "ol_server.h"
#include "ol_fire.h"
#include "ol_combat.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

#define OL_EYE_HEIGHT 60.0f

void ol_server_init(ol_server_t *s, uint32_t now_ms)
{
    memset(s, 0, sizeof(*s));
    ol_game_init(&s->game, now_ms);
    s->now_ms = now_ms;
}

void ol_server_set_now(ol_server_t *s, uint32_t now_ms)
{
    if (!s) return;
    s->now_ms = now_ms;
    ol_game_set_now(&s->game, now_ms);
}

void ol_server_join(ol_server_t *s, int client, int team,
                    const float *origin, float yaw_deg)
{
    ol_client_t *c;
    if (!s || client < 0 || client >= OL_SERVER_MAX_CLIENTS) return;
    c = &s->clients[client];
    memset(c, 0, sizeof(*c));
    ol_equip_init(&c->equip);
    ol_game_join(&s->game, client, team, origin, yaw_deg);
    c->connected = 1;
    c->origin[0] = s->game.players[client].origin[0];
    c->origin[1] = s->game.players[client].origin[1];
    c->origin[2] = s->game.players[client].origin[2];
    c->viewangles[1] = yaw_deg;
}

void ol_server_leave(ol_server_t *s, int client)
{
    if (!s || client < 0 || client >= OL_SERVER_MAX_CLIENTS) return;
    memset(&s->clients[client], 0, sizeof(s->clients[client]));
    ol_game_leave(&s->game, client);
}

void ol_server_respawn(ol_server_t *s, int client)
{
    if (!s || client < 0 || client >= OL_SERVER_MAX_CLIENTS) return;
    if (!s->clients[client].connected) return;
    ol_equip_refill(&s->clients[client].equip);
    s->clients[client].aiming = 0;
    s->clients[client].aim_fraction = 0.0f;
}

int ol_server_step_cmd(ol_server_t *s, int client, const ol_ucmd_t *cmd)
{
    ol_client_t *c;
    ol_equip_cmd_t ec;
    int elapsed;

    if (!s || !cmd || client < 0 || client >= OL_SERVER_MAX_CLIENTS) return 0;
    c = &s->clients[client];
    if (!c->connected) return 0;

    /* dedup by command time */
    if (c->has_cmd_time && cmd->time <= c->last_cmd_time) return 0;
    elapsed = c->has_cmd_time ? (int)(cmd->time - c->last_cmd_time) : 0;
    if (elapsed < 0 || elapsed > 200) elapsed = 200;
    c->last_cmd_time = cmd->time;
    c->has_cmd_time = 1;

    c->viewangles[0] = (float)((int16_t)cmd->pitch * (360.0 / 65536.0));
    c->viewangles[1] = (float)((int16_t)cmd->yaw * (360.0 / 65536.0));
    c->viewangles[2] = (float)((int16_t)cmd->roll * (360.0 / 65536.0));

    /* ADS transition (reference battle_service.c: aiming bit + CODOL_ADS_PER_SEC
     * ramp, clamped to [0,1]). */
    c->aiming = (cmd->buttons & OL_BTN_ADS) != 0;
    {
        float step = (c->aiming ? 1.0f : -1.0f) * 4.0f * (float)elapsed * 0.001f;
        c->aim_fraction += step;
        if (c->aim_fraction > 1.0f) c->aim_fraction = 1.0f;
        if (c->aim_fraction < 0.0f) c->aim_fraction = 0.0f;
    }

    /* A dead client's commands must not consume ammo or emit fire/reload
     * events while waiting for respawn. */
    if (!s->game.players[client].alive) return 0;

    /* Host-side stance toggles (provisional bits: 0x200 crouch, 0x100 prone).
     * The engine's own stance path is not reachable with our pm_type; height
     * and speed constants are the statically confirmed ones (40/11, 0.65/0.2).
     * Debounced by 250 ms so a replayed packet does not flap the stance. */
    {
        int can_toggle = !c->has_stance_time ||
                         (uint32_t)(cmd->time - c->stance_time) >= 250u;
        if (can_toggle && (cmd->buttons & 0x200u) &&
            !(c->prev_buttons & 0x200u)) {
            c->stance = (c->stance == 2) ? 0 : 2;
            c->stance_time = cmd->time;
            c->has_stance_time = 1;
            printf("[server] client%d stance -> %d\n", client, c->stance);
        }
        if (can_toggle && (cmd->buttons & 0x100u) &&
            !(c->prev_buttons & 0x100u)) {
            c->stance = (c->stance == 3) ? 0 : 3;
            c->stance_time = cmd->time;
            c->has_stance_time = 1;
            printf("[server] client%d stance -> %d\n", client, c->stance);
        }
        c->prev_buttons = cmd->buttons;
    }

    ec.time = cmd->time;
    ec.buttons = cmd->buttons;
    ec.weapon = cmd->weapon;
    return ol_equip_step(&c->equip, &ec, elapsed);
}

void ol_server_update_ps(ol_server_t *s, int client,
                         const float origin[3], const float velocity[3],
                         const float viewangles[3])
{
    ol_client_t *c;
    ol_game_player_t *p;
    if (!s || client < 0 || client >= OL_SERVER_MAX_CLIENTS) return;
    c = &s->clients[client];
    p = &s->game.players[client];
    memcpy(c->origin, origin, sizeof(c->origin));
    memcpy(c->velocity, velocity, sizeof(c->velocity));
    memcpy(c->viewangles, viewangles, sizeof(c->viewangles));
    memcpy(p->origin, origin, sizeof(p->origin));
    memcpy(p->velocity, velocity, sizeof(p->velocity));
    memcpy(p->viewangles, viewangles, sizeof(p->viewangles));
}

int ol_server_fire(ol_server_t *s, int client, float wall_distance,
                   ol_fire_hit_t *out_hit)
{
    ol_client_t *c;
    ol_game_player_t *p;
    const ol_weapondef_t *wd;
    float eye[3], dir[3];
    double pitch, yaw;
    ol_fire_hit_t hit;
    ol_damage_result_t res;

    if (!s || client < 0 || client >= OL_SERVER_MAX_CLIENTS) return 0;
    c = &s->clients[client];
    p = &s->game.players[client];
    if (!c->connected || !p->alive) return 0;

    wd = ol_weapondef_for_base(c->equip.slots[c->equip.selected_slot].base_index);
    if (!wd) return 0;

    pitch = (double)c->viewangles[0] * (3.14159265358979 / 180.0);
    yaw   = (double)c->viewangles[1] * (3.14159265358979 / 180.0);
    eye[0] = c->origin[0];
    eye[1] = c->origin[1];
    eye[2] = c->origin[2] + OL_EYE_HEIGHT;
    dir[0] = (float)(cos(pitch) * cos(yaw));
    dir[1] = (float)(cos(pitch) * sin(yaw));
    dir[2] = (float)(-sin(pitch));

    if (!ol_fire_resolve(&s->game, client, eye, dir, 8192.0f, wall_distance, &hit)) {
        if (out_hit) *out_hit = hit;
        return 0;
    }
    ol_damage_apply(&s->game, hit.target, client, wd, hit.distance,
                    hit.hitloc, NULL, &res);
    if (out_hit) *out_hit = hit;
    return 1;
}

int ol_server_selftest(void)
{
    int fails = 0;
    ol_server_t *sp = (ol_server_t *)VirtualAlloc(NULL, sizeof(ol_server_t),
                                                  MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    ol_ucmd_t *cmds = (ol_ucmd_t *)VirtualAlloc(NULL, sizeof(ol_ucmd_t) * 64u,
                                                MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
#define s (*sp)
    int i, fired_count = 0, hits = 0;

    if (!sp || !cmds) return 1;
    memset(cmds, 0, sizeof(ol_ucmd_t) * 64u);
    ol_server_init(&s, 0);
    ol_server_join(&s, 0, 0, NULL, 0.0f);
    {
        float o[3] = { 600.0f, 1371.0f, 32.0f };
        ol_server_join(&s, 1, 1, o, 0.0f);
    }
    if (!s.clients[0].connected || s.game.state != 1) fails++;
    if (s.clients[0].equip.slots[0].clip != 6) fails++;

    /* 32 cmds @16ms, trigger held, weapon 106 -> switch + fire every 96ms */
    memset(cmds, 0, sizeof(ol_ucmd_t) * 64u);
    for (i = 0; i < 32; ++i) {
        cmds[i].time = 16u * (uint32_t)(i + 1);
        cmds[i].buttons = 1;
        cmds[i].weapon = 106;
    }
    for (i = 0; i < 32; ++i) {
        if (ol_server_step_cmd(&s, 0, &cmds[i])) {
            ol_fire_hit_t hit;
            fired_count++;
            if (ol_server_fire(&s, 0, 633.0f, &hit)) hits++;
        }
    }
    if (fired_count != 6) {
        printf("[servertest] fired=%d (want 6)\n", fired_count);
    }
    if (fired_count != 6) fails++;
    if (hits != 3) {
        printf("[servertest] hits=%d (want 3: victim dies on the 3rd)\n", hits);
        fails++;
    }
    if (s.clients[0].equip.slots[1].clip != 30 - fired_count) fails++;
    /* 45 dmg x3 = 135 -> victim dies after the third hit */
    if (s.game.players[1].alive) {
        printf("[servertest] victim hp=%d alive=%d\n",
               s.game.players[1].health, s.game.players[1].alive);
        fails++;
    }
    if (s.game.players[1].deaths != 1 || s.game.players[1].kills != 0) fails++;
    if (s.game.players[0].kills != 1) fails++;

    /* duplicate command time is dropped */
    {
        ol_ucmd_t dup = cmds[31];
        int before = s.clients[0].equip.slots[1].clip;
        ol_server_step_cmd(&s, 0, &dup);
        if (s.clients[0].equip.slots[1].clip != before) fails++;
    }

    /* ADS ramps aim_fraction (reference 4/s) */
    {
        ol_ucmd_t ads;
        memset(&ads, 0, sizeof(ads));
        ads.time = 528;
        ads.buttons = OL_BTN_ADS;
        ol_server_step_cmd(&s, 0, &ads);
        if (!s.clients[0].aiming || s.clients[0].aim_fraction <= 0.0f) {
            printf("[servertest] ads aiming=%d frac=%.3f\n",
                   s.clients[0].aiming, s.clients[0].aim_fraction);
            fails++;
        }
    }

    /* Dead clients must not consume ammo or fire (client 1 is dead here). */
    {
        ol_ucmd_t dc;
        int clip_before = s.clients[1].equip.slots[0].clip;
        memset(&dc, 0, sizeof(dc));
        dc.time = 16;
        dc.buttons = 1;
        dc.weapon = 309;
        if (ol_server_step_cmd(&s, 1, &dc) != 0) fails++;
        if (s.clients[1].equip.slots[0].clip != clip_before) fails++;
    }

    /* Respawn refills the loadout without changing backpack/slot. */
    {
        int cap = s.clients[0].equip.slots[1].capacity;
        int slot = s.clients[0].equip.selected_slot;
        s.clients[0].equip.slots[1].clip = 0;
        s.clients[0].equip.slots[1].reserve = 0;
        ol_server_respawn(&s, 0);
        if (s.clients[0].equip.slots[1].clip != cap) fails++;
        if (s.clients[0].equip.slots[1].reserve != cap * 3) fails++;
        if (s.clients[0].equip.selected_slot != slot) fails++;
    }

    /* Host stance toggles: 0x200 crouch, 0x100 prone, debounced 250 ms. */
    {
        ol_ucmd_t sc;
        memset(&sc, 0, sizeof(sc));
        sc.time = 1000; sc.buttons = 0x200;
        ol_server_step_cmd(&s, 0, &sc);
        if (s.clients[0].stance != 2) fails++;
        sc.time = 1100; sc.buttons = 0;
        ol_server_step_cmd(&s, 0, &sc);
        sc.time = 1200; sc.buttons = 0x200;
        ol_server_step_cmd(&s, 0, &sc);          /* debounced: stays crouch */
        if (s.clients[0].stance != 2) fails++;
        sc.time = 1500; sc.buttons = 0x100;
        ol_server_step_cmd(&s, 0, &sc);
        if (s.clients[0].stance != 3) fails++;
    }

    printf("[servertest] %s (%d failures, fired=%d hits=%d)\n",
           fails ? "FAIL" : "PASS", fails, fired_count, hits);
#undef s
    return fails;
}
