// SPDX-License-Identifier: GPL-2.0-only
#include "doom_app.h"
#include "game.h"
#include <stdio.h>
#include <string.h>
#include "button_events.h"
#include "display.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/sha256.h"
#include "storage.h"
#include "ui.h"
#include "wifi_service.h"

static const char *const skills[] = {
    "I'm too young to die", "Hey, not too rough", "Hurt me plenty", "Ultra-Violence", "Nightmare!"
};
static const char *const pause_menu[] = {"Resume", "Exit"};
enum { SELECT, RUN, PAUSE, DONE };
enum { START, FRAME, STOP, CHECK };
static struct {
    unsigned screen, skill, choice;
    const char *message;
    int result;
    TaskHandle_t task;
    SemaphoreHandle_t ready;
    doom_game_t *game;
    const uint8_t *data;
    esp_partition_mmap_handle_t mapping;
    doom_input_t input;
    int64_t next, start, prev, worst;
    unsigned frames, tics;
    bool suspended, step, shot;
} session;

static void memory(const char *stage)
{
    unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI("doom", "%s heap=%u minimum=%u largest=%u stack=%u", stage,
             (unsigned)heap_caps_get_free_size(caps), (unsigned)heap_caps_get_minimum_free_size(caps),
             (unsigned)heap_caps_get_largest_free_block(caps), (unsigned)uxTaskGetStackHighWaterMark(NULL));
}

static bool map_data(void)
{
    const esp_partition_t *fs = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                                        ESP_PARTITION_SUBTYPE_ANY, "tinypc_fs");
    size_t total, available;
    const void *address;
    if (!fs || fs->address != 0x700000 || fs->size != 0x900000 ||
        storage_space(&total, &available) != ESP_OK || total != 0x5e0000 ||
        doom_data_bytes() > fs->size - total ||
        esp_partition_mmap(fs, total, doom_data_bytes(), ESP_PARTITION_MMAP_DATA,
                           &address, &session.mapping) != ESP_OK) return false;
    session.data = address;
    uint8_t digest[32];
    return !mbedtls_sha256(address, doom_data_bytes(), digest, 0) &&
           !memcmp(digest, doom_digest(), sizeof digest);
}

static int present(void)
{
    doom_game_t *g = session.game;
    int error = doom_render(g);
    if (error) return error;
    if (display_draw_rows(0, 0, 240, 123, doom_row, g) != ESP_OK) return -6;
    p_player_t *p = &doom_world(g)->playerState;
    char hud[56], ammo[12] = "--";
    const p_weaponinfo_t *info = p_weapon_info(p->readyweapon);
    if (info && (unsigned)info->ammo < P_NUMAMMO)
        snprintf(ammo, sizeof ammo, "%d", (int)p->ammo[info->ammo]);
    snprintf(hud, sizeof hud, " E1M%u  HP %3d  ARM %3d  AMMO %3s  %c%c%c  ",
             doom_map_number(g), (int)p->health, (int)p->armorpoints, ammo,
             p->cards[0] ? 'B' : '-', p->cards[1] ? 'Y' : '-', p->cards[2] ? 'R' : '-');
    return display_text(0, 125, hud, p->health <= 25 ? 0xfaa8 : UI_TEXT, 0) == ESP_OK ? 0 : -7;
}

static void reset_clock(void)
{
    session.start = session.prev = esp_timer_get_time();
    session.next = session.start * 35;
    session.frames = session.tics = session.worst = 0;
}

static void stats(void)
{
    if (!session.frames) return;
    ESP_LOGI("doom", "frames=%u tics=%u avg_x100=%u slowest_x100=%u max_us=%lld",
             session.frames, session.tics,
             (unsigned)(session.frames * 100000000LL / (session.prev - session.start)),
             (unsigned)(100000000LL / session.worst), (long long)session.worst);
    memory("FRAME");
}

static int frame(void)
{
    int64_t now = esp_timer_get_time();
    // Keep fractional tic deadlines. A slow panel skips pictures, never game tics.
    for (int i = 0; i < 4 && session.next <= now * 35; i++) {
        doom_input_t command = session.input;
        command.forward |= session.step;
        command.attack |= session.shot;
        session.step = session.shot = false;
        int result = doom_tic(session.game, command);
        session.input.turn = 0;
        session.input.cycle = false;
        if (result) return result;
        session.tics++;
        session.next += 1000000;
    }
    int result = present();
    now = esp_timer_get_time();
    if (now - session.prev > session.worst) session.worst = now - session.prev;
    session.prev = now;
    if (++session.frames % 120 == 0) stats();
    return result;
}

#ifdef CONFIG_TINYPC_DOOM_TEST
static void check_maps(void);
#endif

// Only one synchronous request is outstanding. A separate stack is needed for
// the BSP traversal. The shell and renderer never touch the LCD concurrently.
static void worker(void *arg)
{
    for (;;) {
        uint32_t command;
        xTaskNotifyWait(0, UINT32_MAX, &command, portMAX_DELAY);
        if (command == STOP) {
            doom_free(session.game);
            session.game = NULL;
            if (session.data) esp_partition_munmap(session.mapping);
            session.data = NULL;
            memory("FREED");
            xSemaphoreGive(session.ready);
            vTaskDelete(NULL);
            return;
        }
        if (command == START) {
            memory("OFFLINE");
            session.result = -10;
            if (map_data()) {
                memory("MAPPED");
                session.game = doom_open(session.data, session.skill, 1);
                session.result = session.game ? 0 : -11;
                memory("OPEN");
            }
        } else if (command == FRAME) {
            session.result = frame();
        }
#ifdef CONFIG_TINYPC_DOOM_TEST
        else if (command == CHECK) check_maps();
#endif
        xSemaphoreGive(session.ready);
    }
}

static void request(unsigned command)
{
    xTaskNotify(session.task, command, eSetValueWithOverwrite);
    xSemaphoreTake(session.ready, portMAX_DELAY);
}

static void release(void)
{
    button_events_fast_hold(false);
    if (session.task) {
        request(STOP);
        session.task = NULL;
    }
    if (session.ready) {
        vSemaphoreDelete(session.ready);
        session.ready = NULL;
    }
    if (session.suspended) {
        wifi_service_game_resume();
        session.suspended = false;
    }
}

static void finish(void)
{
    ESP_LOGI("doom", "END code=%d", session.result);
    release();
    session.screen = DONE;
    session.message = session.result == 1 ? "Episode complete" :
                      session.result == -10 ? "Game data unavailable" :
                      session.result == -11 ? "Low memory" : "Game stopped";
    ui_clear();
    ui_title("DOOM");
    ui_line(8, 55, 224, ui_tr(session.message), UI_TEXT, UI_BG);
}

static void resume(void)
{
    session.screen = RUN;
    session.step = session.shot = false;
    session.input = (doom_input_t){0};
    display_fill(0, 123, 240, 12, 0);
    button_events_fast_hold(true);
    reset_clock();
}

static void start(void)
{
    ui_clear();
    ui_title("DOOM");
    ui_line(8, 54, 224, ui_tr("Loading"), UI_ACCENT, UI_BG);
    session.result = -11;
    session.suspended = wifi_service_game_suspend();
    session.ready = xSemaphoreCreateBinary();
    if (session.suspended && session.ready &&
        xTaskCreatePinnedToCore(worker, "doom", 12288, NULL, 2, &session.task, 1) == pdPASS) {
        request(START);
    }
    if (session.result) finish();
    else resume();
}

bool doom_playing(void) { return session.screen == RUN; }

void doom_frame(void)
{
    if (!doom_playing()) return;
    request(FRAME);
    if (session.result) finish();
}

static void open_game(void *ctx)
{
    memset(&session, 0, sizeof session);
    session.skill = P_SKILL_MEDIUM;
}

static void close_game(void *ctx)
{
    release();
    session.screen = SELECT;
}

static app_action_t input(void *ctx, button_event_t e)
{
    bool hold = e == BUTTON_EVENT_LEFT_HOLD || e == BUTTON_EVENT_RIGHT_HOLD;
    bool tap = e == BUTTON_EVENT_LEFT_TAP || e == BUTTON_EVENT_RIGHT_TAP;
    if (session.screen == RUN) {
        switch (e) {
        case BUTTON_EVENT_LEFT_TAP: session.input.turn += 1820; break;
        case BUTTON_EVENT_RIGHT_TAP: session.input.turn -= 1820; break;
        case BUTTON_EVENT_LEFT_HOLD: session.step = session.input.forward = true; break;
        case BUTTON_EVENT_RIGHT_HOLD: session.shot = session.input.attack = true; break;
        case BUTTON_EVENT_RELEASE: session.input.forward = session.input.attack = false; break;
        case BUTTON_EVENT_BOTH_HOLD: session.input.cycle = true; break;
        case BUTTON_EVENT_BOTH_TAP:
            session.screen = PAUSE;
            session.choice = 0;
            button_events_fast_hold(false);
            stats();
            return APP_REDRAW_PAGE;
        default: break;
        }
        return APP_KEEP;
    }
    if (session.screen == DONE)
        return hold || e == BUTTON_EVENT_BOTH_TAP ? APP_CLOSE : APP_KEEP;
    if (session.screen == PAUSE) {
        if (tap) {
            session.choice ^= 1;
            return APP_REDRAW;
        }
        if (hold && session.choice) return APP_CLOSE;
        if (hold || e == BUTTON_EVENT_BOTH_TAP) resume();
    } else if (tap) {
        session.skill = (session.skill + (e == BUTTON_EVENT_LEFT_TAP ? 1 : 4)) % 5;
        return APP_REDRAW;
    } else if (hold) {
        start();
    } else if (e == BUTTON_EVENT_BOTH_TAP || e == BUTTON_EVENT_BOTH_HOLD) {
        return APP_CLOSE;
    }
    return APP_KEEP;
}

static void draw(void *ctx, bool page)
{
    if (session.screen == RUN || session.screen == DONE) return;
    bool paused = session.screen == PAUSE;
    if (page) {
        ui_clear();
        ui_title(paused ? "Paused" : "DOOM  E1");
    }
    for (unsigned i = 0; i < (paused ? 2 : 5); i++)
        ui_row(7, 25 + i*22, 226, 22, paused ? ui_tr(pause_menu[i]) : skills[i],
               i == (paused ? session.choice : session.skill));
}

const app_t doom_app = {.name = "DOOM", .open = open_game, .close = close_game,
                        .draw = draw, .input = input, .button_lifecycle = true};

#ifdef CONFIG_TINYPC_DOOM_TEST
#include "doom_test.inc"
#endif
