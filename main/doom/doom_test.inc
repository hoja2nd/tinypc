// SPDX-License-Identifier: GPL-2.0-only
#include "p_spec.h"
#include "p_map.h"
#include "p_inter.h"
#include "r_tables.h"
#include "buttons.h"

static int face(p_level_t *l, int special)
{
    r_mobj_t *p = l->player;
    for (int i = 0; i < l->lineCount; i++) {
        if (l->lineSpecial[i] != special) continue;
        doom_line_t line;
        doom_vertex_t a, b;
        doom_map_get_line(l->map, i, &line);
        doom_map_get_vertex(l->map, line.v1, &a);
        doom_map_get_vertex(l->map, line.v2, &b);
        p->angle = p_point_to_angle(b.x-a.x, b.y-a.y) + ANG90;
        p->x = a.x/2 + b.x/2 - 32*r_fine_cosine(p->angle);
        p->y = a.y/2 + b.y/2 - 32*r_fine_sine[p->angle >> ANGLETOFINESHIFT];
        if (tiny_use_target(&l->context, p) != i) continue;
        if (!p_line_front_sector(l->map, &line, &p->sector)) continue;
        p->floorz = p->z = l->sectors[p->sector].floorHeight;
        p->ceilingz = l->sectors[p->sector].ceilingHeight;
        p->momx = p->momy = p->momz = 0;
        return i;
    }
    return -1;
}

// Starting from a fresh E1M1, send only tic commands. No player relocation,
// inventory grants, or map edits in this replay. Render every fourth tic.
static void walk_hangar(void)
{
    static const char route[] =
          "W33 R9 W33 S12 L9 W113 S15 R5 W28 S20 R4 W40 S20 W25 F66 R4 W34 S15 L4 W125 S15 "
        "R10 F53 W76 S12 L3 W52 S18 R4 W42 S18 L2 W83 S30 W30 L1 F188 W39 R1 S15 W44 S30 W14 R9 W17 S22";
    doom_free(session.game);
    doom_game_t *g = session.game = doom_open(session.data, 0, 1);
    if (!g) {
        ESP_LOGE("doom", "replay load failed");
        return;
    }
    int tick = 0, kills = 0, pickups = 0, rc = 0;
    p_player_t *p = &doom_world(g)->playerState;
    for (const char *s = route; *s && !rc && doom_map_number(g) == 1;) {
        char key = *s++;
        int count = 0;
        while (*s >= '0' && *s <= '9') count = count*10 + *s++ - '0';
        if (*s == ' ') s++;
        doom_input_t cmd = {.turn = key == 'L' ? 1820 : key == 'R' ? -1820 : 0,
                            .attack = key == 'F', .forward = key == 'W'};
        while (count-- && !rc && doom_map_number(g) == 1) {
            kills = p->killcount;
            int bonus = p->bonuscount;
            rc = doom_tic(g, cmd);
            if (p->bonuscount > bonus) pickups++;
            if (!(++tick % 4) && !rc) {
                rc = present();
                vTaskDelay(1);
            }
        }
    }
    if (!rc) rc = present();
    ESP_LOGI("doom", "replay tics=%d kills=%d bonus_events=%d hp=%d ammo=%d next=%u rc=%d",
             tick, kills, pickups, (int)p->health, (int)p->ammo[0], doom_map_number(g), rc);
}

static void check_finale(doom_game_t *g)
{
    p_level_t *l = doom_world(g);
    int tag = p_find_sector_from_line_tag(&l->context, 666, -1);
    if (tag < 0) {
        ESP_LOGE("doom", "missing boss arena");
        return;
    }
    fixed_t floor = l->sectors[tag].floorHeight;
    int bosses = 0, rc = 0;
    for (const r_mobj_t *m = p_level_first_mobj(l); m; m = p_level_next_mobj(m)) {
        if (m->type != MT_BRUISER) continue;
        p_damage_mobj(&l->context, (r_mobj_t *)m, l->player, l->player, 1500);
        bosses++;
    }
    for (int n = 0; n < 64 && !rc; n++) rc = doom_tic(g, (doom_input_t){0});
    bool lowered = l->sectors[tag].floorHeight < floor;
    for (unsigned i = 0; i < l->sectorCount && !rc; i++) {
        if (l->sectors[i].special != 11) continue;
        l->player->sector = i;
        l->player->z = l->player->floorz = l->sectors[i].floorHeight;
        l->playerState.health = l->player->health = 10;
        rc = doom_tic(g, (doom_input_t){0});
        break;
    }
    ESP_LOGI("doom", "bosses=%d lowered=%d victory=%d", bosses, lowered, rc);
}

static void check_maps(void)
{
    walk_hangar();
    doom_input_t idle = {0};
    unsigned passed = 0;
    for (int skill = 0; skill < 5; skill++) {
        for (int map = 1; map <= 9; map++) {
            doom_free(session.game);
            session.game = doom_open(session.data, skill, map);
            if (session.game && !doom_tic(session.game, idle) && !present()) {
                passed++;
                if (skill == 2 && map == 3 && face(doom_world(session.game), 11) >= 0) {
                    int rc = doom_tic(session.game, idle);
                    ESP_LOGI("doom", "normal E1M3 next=%u rc=%d", doom_map_number(session.game), rc);
                }
            } else ESP_LOGE("doom", "load failed skill=%d map=%d", skill, map);
            vTaskDelay(1);
        }
    }
    ESP_LOGI("doom", "map/skill passes=%u/45", passed);
    for (int i = 1; i <= 9; i++) {
        doom_free(session.game);
        session.game = doom_open(session.data, 3, i);
        doom_game_t *g = session.game;
        if (!g) {
            ESP_LOGE("doom", "map=%d load failed", i);
            continue;
        }
        p_level_t *l = doom_world(g);
        int rc = doom_tic(g, idle);
        if (!rc) rc = present();
        ESP_LOGI("doom", "map=%d render=%d zone=%u objects=%u", i, rc,
                 (unsigned)z_stats(&l->zone).inUse, (unsigned)p_level_mobj_count(l));
        if (i == 1 && face(l, 1) >= 0) {
            doom_tic(g, idle);
            unsigned hits = l->playerState.useTriggers;
            for (int n = 0; n < 6; n++) doom_tic(g, idle);
            ESP_LOGI("doom", "door hits=%u repeat=%u", hits, (unsigned)l->playerState.useTriggers-hits);
            for (int n = 0; n < 350; n++) {
                doom_tic(g, idle);
                if (!(n % 10)) vTaskDelay(1);
            }
            l->player->angle += ANG180;
            doom_tic(g, idle);
            face(l, 1);
            doom_tic(g, idle);
            ESP_LOGI("doom", "door reuse=%u", (unsigned)l->playerState.useTriggers-hits);
        }
        if (i == 2 && face(l, 28) >= 0) {
            doom_tic(g, idle);
            unsigned locked = l->playerState.useTriggers;
            l->player->angle += ANG180;
            doom_tic(g, idle);
            p_give_card(&l->playerState, P_IT_REDCARD);
            face(l, 28);
            doom_tic(g, idle);
            ESP_LOGI("doom", "red locked=%u unlocked=%u", locked, (unsigned)l->playerState.useTriggers);
            doom_tic(g, idle);
            int sw = face(l, 103);
            if (sw >= 0) {
                doom_tic(g, idle);
                ESP_LOGI("doom", "switch 103 consumed=%d", l->lineSpecial[sw] == 0);
            }
        }
        if (i == 8) {
            check_finale(g);
        } else {
            int special = i == 3 ? 51 : 11;
            int line = face(l, special);
            if (line < 0) { ESP_LOGW("doom", "no fixture exit map=%d", i); continue; }
            l->player->angle += ANG45;
            bool oblique = tiny_use_target(&l->context, l->player) == line;
            l->player->angle += ANG180 - ANG45;
            doom_tic(g, idle);
            face(l, special);
            rc = doom_tic(g, idle);
            if (!rc) rc = doom_tic(g, idle);
            if (!rc) rc = present();
            ESP_LOGI("doom", "exit=%d oblique=%d next=%u rc=%d", i, oblique, doom_map_number(g), rc);
        }
        vTaskDelay(1);
    }
}

void doom_hardware_test(void)
{
    size_t total, avail;
    storage_space(&total, &avail);
    ESP_LOGI("doom", "test cpu=%d files=%u/%u", CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ, total-avail, total);
    button_gesture_t b = {0};
    assert(button_gesture_update(&b, BUTTON_LEFT, 1000) == BUTTON_EVENT_NONE);
    b.fast_hold = true;
    assert(button_gesture_update(&b, BUTTON_BOTH, 45000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&b, BUTTON_BOTH, 395000) == BUTTON_EVENT_BOTH_HOLD);
    assert(button_gesture_update(&b, BUTTON_RIGHT, 450000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&b, 0, 470000) == BUTTON_EVENT_NONE);
    for (int pass = 0; pass < 5; pass++) {
        for (int n = 0; n < 150 && wifi_service_status()!=WIFI_STATUS_CONNECTED; n++) vTaskDelay(100);
        ESP_LOGI("doom", "pass=%d wifi=%d", pass, wifi_service_status());
        memory("BEFORE");
        open_game(NULL);
        draw(NULL, true);
        input(NULL, BUTTON_EVENT_LEFT_HOLD);
        if (!doom_playing()) break;
        p_level_t *l = doom_world(session.game);
        fixed_t x = l->player->x, y = l->player->y;
        angle_t a = l->player->angle;
        for (int f = 0; f < (pass ? 20 : 120) && doom_playing(); f++) {
            if (f==1) input(NULL, BUTTON_EVENT_LEFT_TAP);
            if (f==4) {
                ESP_LOGI("doom", "turn=%u", (unsigned)(l->player->angle-a));
                input(NULL, BUTTON_EVENT_RIGHT_TAP);
            }
            if (f==8) {
                ESP_LOGI("doom", "returned=%d", l->player->angle==a);
                input(NULL, BUTTON_EVENT_LEFT_HOLD);
            }
            if (f==19) {
                input(NULL, BUTTON_EVENT_RELEASE);
                input(NULL, BUTTON_EVENT_RIGHT_HOLD);
            }
            if (f==60) {
                input(NULL, BUTTON_EVENT_RELEASE);
                input(NULL, BUTTON_EVENT_BOTH_HOLD);
            }
            vTaskDelay(1);
            doom_frame();
        }
        if (!doom_playing()) break;
        ESP_LOGI("doom", "moved=%d ammo=%d weapon=%d", x!=l->player->x || y!=l->player->y,
                 (int)l->playerState.ammo[0], (int)l->playerState.readyweapon);
        input(NULL, BUTTON_EVENT_BOTH_TAP);
        draw(NULL, true);
        int tic = l->leveltime;
        vTaskDelay(500);
        doom_frame();
        assert(l->leveltime == tic && !session.choice);
        input(NULL, BUTTON_EVENT_LEFT_HOLD);
        doom_frame();
        if (!doom_playing()) break;
        ESP_LOGI("doom", "pause delta after resume=%d", (int)(l->leveltime-tic));
        if (!pass) request(CHECK);
        input(NULL, BUTTON_EVENT_BOTH_TAP);
        input(NULL, BUTTON_EVENT_LEFT_TAP);
        assert(input(NULL, BUTTON_EVENT_RIGHT_HOLD) == APP_CLOSE);
        close_game(NULL);
        vTaskDelay(300);
        memory("CLOSED");
    }
    for (int n = 0; n < 150 && wifi_service_status()!=WIFI_STATUS_CONNECTED; n++) vTaskDelay(100);
    ESP_LOGI("doom", "RESTORED wifi=%d", wifi_service_status());
}
