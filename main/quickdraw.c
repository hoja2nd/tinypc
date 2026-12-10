#include "quickdraw.h"

#include <inttypes.h>
#include <stdio.h>
#include "board.h"
#include "button_events.h"
#include "display.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "quickdraw_rank.h"
#include "quickdraw_scene.h"
#include "ui.h"

enum {
    SECOND_US = 1000000, IDLE_STEP_US = 200000, RESULT_STEP_US = 85000, RESULT_LAST_FRAME = 4,
    SIGNAL_X = 78, SIGNAL_Y = 52, SIGNAL_WIDTH = 84, SIGNAL_HEIGHT = 16,
    DUSK = 0x2945, AMBER = 0xff0b, SAND = 0xff19, RUST = 0x9167,
};

typedef enum { LOADING, READY, PREPARING, COUNTDOWN, DRAW_SIGNAL, WAITING, RESULT, UNAVAILABLE } phase_t;
typedef enum { EARLY, WON, LOST } outcome_t;
typedef enum { DUEL, RECORD, CATALOG, PANEL_COUNT } panel_t;

typedef struct {
    phase_t phase;
    outcome_t outcome;
    duel_record_t record;
    int digit;
    unsigned opponent;
    int64_t rival_us;
    bool running;
    bool armed;
    bool shot_release_handled;
    bool save_error;
    int64_t countdown_end;
    int64_t shot_us;
    int64_t signal_us;
    int64_t reaction_us;
    int64_t result_at;
} round_t;

static const char *TAG = "quickdraw";
#if CONFIG_TINYPC_PLATFORM_TESTS
static const char *const record_file = "quickdraw-ui-test.v1";
#else
static const char *const record_file = "quickdraw-ranked.v1";
#endif
static portMUX_TYPE round_lock = portMUX_INITIALIZER_UNLOCKED;
static round_t round_state;
static TaskHandle_t worker;
static StaticSemaphore_t stopped_storage;
static SemaphoreHandle_t stopped;
static bool owns_gpio_service;
static bool shot_handler_installed;
static panel_t panel;

static struct {
    bool valid;
    phase_t phase;
    int digit;
    unsigned opponent;
    panel_t panel;
    int64_t result_at;
    duel_pose_t player;
    duel_pose_t rival;
} painted;

static unsigned roll(unsigned limit)
{
    // Rejection keeps all slots equally likely, including the lone Outlaw slot.
    uint32_t threshold = (uint32_t)(0u - limit) % limit;
    uint32_t random;
    do {
        random = esp_random();
    } while (random < threshold);
    return random % limit;
}

static void IRAM_ATTR capture_shot(void *context)
{
    int64_t now = esp_timer_get_time();
    BaseType_t wake = pdFALSE;
    portENTER_CRITICAL_ISR(&round_lock);
    bool first = round_state.armed && round_state.shot_us == 0;
    if (first) {
        round_state.shot_us = now;
    }
    portEXIT_CRITICAL_ISR(&round_lock);
    if (first) {
        vTaskNotifyGiveFromISR(worker, &wake);
        if (wake) {
            portYIELD_FROM_ISR();
        }
    }
}

static void finish_round(outcome_t outcome, int64_t reaction, int64_t now)
{
    round_state.phase = RESULT;
    round_state.outcome = outcome;
    round_state.reaction_us = reaction;
    round_state.result_at = now;
    round_state.armed = false;
    if (outcome != EARLY && round_state.shot_us) {
        duel_record_reaction(&round_state.record, reaction);
    }
    duel_record_finish(&round_state.record, outcome == WON);
}

static bool update_round(int64_t now)
{
    if (round_state.phase == COUNTDOWN) {
        if (round_state.shot_us != 0) {
            finish_round(EARLY, 0, now);
            return true;
        }
        int64_t remaining = round_state.countdown_end - now;
        if (remaining <= 0) {
            round_state.phase = DRAW_SIGNAL;
            return true;
        }
        int digit = (remaining + SECOND_US - 1) / SECOND_US;
        if (digit != round_state.digit) {
            round_state.digit = digit;
            return true;
        }
    } else if (round_state.phase == WAITING) {
        if (round_state.shot_us != 0) {
            int64_t reaction = round_state.shot_us - round_state.signal_us;
            outcome_t outcome = reaction < 0 ? EARLY : duel_shot_wins(reaction, round_state.rival_us) ? WON : LOST;
            finish_round(outcome, reaction < 0 ? 0 : reaction, now);
            return true;
        }
        if (now - round_state.signal_us >= round_state.rival_us) {
            finish_round(LOST, 0, now);
            return true;
        }
    }
    return false;
}

static int frame_at(const round_t *round, int64_t now)
{
    if (round->phase == READY) {
        return (now / IDLE_STEP_US) % 2;
    }
    if (round->phase == RESULT) {
        int frame = (now - round->result_at) / RESULT_STEP_US;
        return frame > RESULT_LAST_FRAME ? RESULT_LAST_FRAME : frame;
    }
    return RESULT_LAST_FRAME;
}

static void prepare_round(duel_record_t record)
{
    unsigned opponent = duel_opponent_at(roll(DUEL_ROLL_SLOTS));
#if CONFIG_TINYPC_PLATFORM_TESTS
    static bool first_fixture = true;
    if (first_fixture) {
        first_fixture = false;
        opponent = duel_opponent_at(999);
    }
#endif
    const duel_opponent_t *profile = &duel_opponents[opponent];
    int64_t rival = (profile->first_ms + roll(profile->last_ms - profile->first_ms + 1)) * 1000LL;
    duel_record_start(&record, opponent);
    esp_err_t saved = duel_record_save(&record, record_file);
    portENTER_CRITICAL(&round_lock);
    if (saved == ESP_OK) {
        round_state.record = record;
        round_state.opponent = opponent;
        round_state.rival_us = rival;
        round_state.digit = 3;
        round_state.shot_us = 0;
        round_state.signal_us = 0;
        round_state.result_at = 0;
        round_state.reaction_us = 0;
        round_state.shot_release_handled = false;
        round_state.armed = round_state.running;
        round_state.countdown_end = esp_timer_get_time() + 3 * SECOND_US;
        round_state.phase = COUNTDOWN;
    } else {
        round_state.save_error = true;
        round_state.phase = UNAVAILABLE;
    }
    portEXIT_CRITICAL(&round_lock);
    ESP_LOGI(TAG, "OPPONENT slot_group=%u rival_us=%" PRId64 " catalog=%" PRIu32 " storage=%s",
             opponent, rival, record.discovered, esp_err_to_name(saved));
}

static void play_rounds(void *context)
{
    duel_record_t record;
    esp_err_t result = duel_record_load(&record, record_file);
    if (result == ESP_OK && record.pending) {
        duel_record_finish(&record, false);
        result = duel_record_save(&record, record_file);
    }
    portENTER_CRITICAL(&round_lock);
    if (result == ESP_OK) {
        round_state.record = record;
    }
    round_state.save_error = result != ESP_OK;
    round_state.phase = result == ESP_OK ? READY : UNAVAILABLE;
    portEXIT_CRITICAL(&round_lock);
    if (result == ESP_OK) {
        ESP_LOGI(TAG, "RANK_LOADED streak=%" PRIu32 " best=%" PRIu32 " wins=%" PRIu32 " catalog=%" PRIu32,
                 record.streak, record.best, record.wins, record.discovered);
    }

    bool redraw = true;
    int last_frame = -1;
    phase_t last_phase = LOADING;
    for (;;) {
        portENTER_CRITICAL(&round_lock);
        bool active = round_state.running;
        bool changed = active && update_round(esp_timer_get_time());
        round_t snapshot = round_state;
        portEXIT_CRITICAL(&round_lock);
        if (!active) {
            if (snapshot.record.pending) {
                duel_record_finish(&snapshot.record, false);
                esp_err_t saved = duel_record_save(&snapshot.record, record_file);
                ESP_LOGI(TAG, "ABANDONED storage=%s", esp_err_to_name(saved));
            }
            break;
        }
        if (snapshot.phase == PREPARING) {
            prepare_round(snapshot.record);
            redraw = true;
            continue;
        }
        int frame = frame_at(&snapshot, esp_timer_get_time());
        redraw |= changed || ((snapshot.phase == READY || snapshot.phase == RESULT) &&
                              (snapshot.phase != last_phase || frame != last_frame));
        last_phase = snapshot.phase;
        last_frame = frame;
        if (redraw && button_events_notify_app()) {
            redraw = false;
        }
        if (changed && snapshot.phase == RESULT) {
            esp_err_t saved = duel_record_save(&snapshot.record, record_file);
            if (saved != ESP_OK) {
                portENTER_CRITICAL(&round_lock);
                round_state.save_error = true;
                round_state.phase = UNAVAILABLE;
                portEXIT_CRITICAL(&round_lock);
                redraw = true;
            }
            ESP_LOGI(TAG, "RESULT outcome=%u reaction_us=%" PRId64 " left_edge_us=%" PRId64
                     " signal_us=%" PRId64 " rival_us=%" PRId64 " streak=%" PRIu32 " storage=%s",
                     snapshot.outcome, snapshot.reaction_us, snapshot.shot_us, snapshot.signal_us,
                     snapshot.rival_us, snapshot.record.streak, esp_err_to_name(saved));
        }
        TickType_t wait = pdMS_TO_TICKS(5);
        if (snapshot.phase == READY) {
            wait = pdMS_TO_TICKS(100);
        } else if (snapshot.phase == RESULT) {
            wait = frame < RESULT_LAST_FRAME ? pdMS_TO_TICKS(20) : portMAX_DELAY;
        } else if (snapshot.phase == UNAVAILABLE) {
            wait = portMAX_DELAY;
        }
        ulTaskNotifyTake(pdTRUE, redraw ? pdMS_TO_TICKS(5) : wait);
    }
    xSemaphoreGive(stopped);
    vTaskDelete(NULL);
}

void quickdraw_open(void *context)
{
    panel = DUEL;
    painted.valid = false;
    round_state = (round_t){.phase = LOADING, .running = true};
    stopped = xSemaphoreCreateBinaryStatic(&stopped_storage);
    esp_err_t install = gpio_install_isr_service(ESP_INTR_FLAG_IRAM);
    owns_gpio_service = install == ESP_OK;
    if (install == ESP_OK || install == ESP_ERR_INVALID_STATE) {
        esp_err_t result = gpio_set_intr_type(BOARD_BUTTON_LEFT, GPIO_INTR_NEGEDGE);
        if (result == ESP_OK && xTaskCreate(play_rounds, "quickdraw", 3072, NULL, tskIDLE_PRIORITY + 1, &worker) == pdPASS) {
            result = gpio_isr_handler_add(BOARD_BUTTON_LEFT, capture_shot, NULL);
            if (result == ESP_OK) {
                shot_handler_installed = true;
                return;
            }
        }
    }
    quickdraw_close(context);
    round_state.phase = UNAVAILABLE;
}

void quickdraw_close(void *context)
{
    if (shot_handler_installed) {
        gpio_intr_disable(BOARD_BUTTON_LEFT);
        gpio_isr_handler_remove(BOARD_BUTTON_LEFT);
        shot_handler_installed = false;
    }
    if (worker) {
        portENTER_CRITICAL(&round_lock);
        round_state.running = false;
        round_state.armed = false;
        portEXIT_CRITICAL(&round_lock);
        xTaskNotifyGive(worker);
        xSemaphoreTake(stopped, portMAX_DELAY);
        worker = NULL;
    }
    if (owns_gpio_service) {
        gpio_uninstall_isr_service();
        owns_gpio_service = false;
    }
}

app_action_t quickdraw_input(void *context, button_event_t event)
{
    if (event == BUTTON_EVENT_BOTH_TAP || event == BUTTON_EVENT_BOTH_HOLD) {
        if (panel != DUEL) {
            panel = DUEL;
            return APP_REDRAW_PAGE;
        }
        return APP_CLOSE;
    }
    portENTER_CRITICAL(&round_lock);
    phase_t phase = round_state.phase;
    bool left = event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_LEFT_HOLD;
    if (left && round_state.shot_us && !round_state.shot_release_handled) {
        round_state.shot_release_handled = true;
        portEXIT_CRITICAL(&round_lock);
        return APP_KEEP;
    }
    if (phase != READY && phase != RESULT) {
        portEXIT_CRITICAL(&round_lock);
        return APP_KEEP;
    }
    if (event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_RIGHT_TAP) {
        panel = (panel + (event == BUTTON_EVENT_LEFT_TAP ? 1 : PANEL_COUNT - 1)) % PANEL_COUNT;
        portEXIT_CRITICAL(&round_lock);
        return APP_REDRAW_PAGE;
    }
    bool start = panel == DUEL && (event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD);
    if (start) {
        round_state.phase = PREPARING;
    }
    portEXIT_CRITICAL(&round_lock);
    if (start) {
        xTaskNotifyGive(worker);
        return APP_REDRAW;
    }
    return APP_KEEP;
}

static void draw_signal(void)
{
    int64_t before = esp_timer_get_time();
    ESP_ERROR_CHECK(display_text_scaled(SIGNAL_X, SIGNAL_Y, " DRAW! ", 2, DUSK, AMBER));
    int64_t after = esp_timer_get_time();
    portENTER_CRITICAL(&round_lock);
    round_state.signal_us = after;
    round_state.phase = WAITING;
    portEXIT_CRITICAL(&round_lock);
    xTaskNotifyGive(worker);
    painted.digit = -1;
    painted.phase = WAITING;
    ESP_LOGI(TAG, "DRAW_TRANSFER us=%" PRId64, after - before);
}

static void draw_tabs(void)
{
    static const char *const labels[] = {"대련", "기록", "도감"};
    ESP_ERROR_CHECK(display_fill(0, 113, BOARD_LCD_WIDTH, 22, DUSK));
    for (unsigned i = 0; i < PANEL_COUNT; ++i) {
        uint16_t color = i == panel ? RUST : DUSK;
        int x = 3 + i * 79;
        ESP_ERROR_CHECK(display_fill(x, 114, 76, 20, color));
        ui_line(x + 18, 116, 44, ui_tr(labels[i]), SAND, color);
    }
}

static void draw_panel(const round_t *round)
{
    ui_clear();
    if (panel == RECORD) {
        bool ko = ui_language() == UI_KOREAN;
        ui_line(8, 5, 224, ui_tr("연승 기록"), UI_ACCENT, UI_BG);
        char stat[64];
        const char *best_rank = ui_tr(duel_rank_name(duel_rank_at(round->record.best)));
        snprintf(stat, sizeof(stat), ko ? "%s (최고 %" PRIu32 "연승)" : "%s (best %" PRIu32 " wins)",
                 best_rank, round->record.best);
        ui_line(8, 30, 224, stat, UI_TEXT, UI_BG);
        snprintf(stat, sizeof(stat), ko ? "현재 연승 %" PRIu32 : "Streak %" PRIu32, round->record.streak);
        ui_line(8, 51, 224, stat, UI_TEXT, UI_BG);
        snprintf(stat, sizeof(stat), ko ? "누적 승리 %" PRIu32 : "Wins %" PRIu32, round->record.wins);
        ui_line(8, 71, 224, stat, UI_TEXT, UI_BG);
        if (round->record.fastest_plus_one) {
            uint32_t us = round->record.fastest_plus_one - 1;
            snprintf(stat, sizeof(stat), ko ? "최고 속도 %" PRIu32 ".%03" PRIu32 " ms" :
                     "Fastest %" PRIu32 ".%03" PRIu32 " ms", us / 1000, us % 1000);
        } else {
            snprintf(stat, sizeof(stat), "%s --", ko ? "최고 속도" : "Fastest");
        }
        ui_line(8, 91, 224, stat, UI_TEXT, UI_BG);
    } else {
        ui_line(8, 5, 224, ui_tr("희귀 상대 도감"), UI_ACCENT, UI_BG);
        for (unsigned i = DUEL_RARE_FIRST; i < DUEL_OPPONENTS; ++i) {
            bool known = round->record.discovered & (1u << i);
            ui_line(8, 26 + (i - DUEL_RARE_FIRST) * 20, 224,
                    known ? ui_tr(duel_opponents[i].name) : "????", known ? UI_TEXT : UI_MUTED, UI_BG);
        }
    }
    draw_tabs();
}

static void draw_score(const round_t *round)
{
    quickdraw_landscape(0, 0, BOARD_LCD_WIDTH, 36);
    if (round->phase == READY || round->phase == LOADING || round->phase == PREPARING) {
        ui_line(68, 8, 104, ui_tr("마지막 종소리"), SAND, DUSK);
        return;
    }
    if (round->phase == COUNTDOWN) {
        const char *rank = ui_tr(duel_rank_name(duel_rank_at(round->record.streak)));
        char versus[64];
        snprintf(versus, sizeof(versus), "%s (%s)", ui_language() == UI_KOREAN ? "플레이어" : "Player", rank);
        ui_line(8, 1, 224, versus, SAND, DUSK);
        snprintf(versus, sizeof(versus), "VS  %s", ui_tr(duel_opponents[round->opponent].name));
        ui_line(8, 18, 224, versus, AMBER, DUSK);
        return;
    }
    ui_line(4, 2, 124, duel_opponents[round->opponent].name, SAND, DUSK);
    if (round->phase == RESULT) {
        static const char *const outcomes[] = {"조기 발사", "승리", "패배"};
        ui_line(132, 2, 104, outcomes[round->outcome], AMBER, DUSK);
        char you[22] = "You --";
        if (round->outcome != EARLY && round->shot_us) {
            uint32_t us = round->reaction_us;
            snprintf(you, sizeof(you), "You %" PRIu32 ".%03" PRIu32 " ms", us / 1000, us % 1000);
        }
        char rival[23];
        snprintf(rival, sizeof(rival), "Rival %" PRIu32 " ms", (uint32_t)(round->rival_us / 1000));
        ui_line(4, 19, 116, you, SAND, DUSK);
        ui_line(122, 19, 114, rival, SAND, DUSK);
    }
}

static void poses(const round_t *round, int frame, duel_pose_t *player, duel_pose_t *rival)
{
    *player = DUEL_IDLE;
    *rival = DUEL_IDLE;
    if (round->phase == READY && frame) {
        *player = DUEL_BREATHE;
        *rival = DUEL_BREATHE;
    } else if (round->phase == RESULT) {
        static const duel_pose_t fire[] = {DUEL_FIRE, DUEL_AIM, DUEL_AIM, DUEL_IDLE, DUEL_IDLE};
        static const duel_pose_t fall[] = {DUEL_IDLE, DUEL_HIT, DUEL_TUMBLE, DUEL_DOWN, DUEL_DOWN};
        if (round->outcome == WON) {
            *player = fire[frame];
            *rival = fall[frame];
        } else if (round->outcome == LOST) {
            *player = fall[frame];
            *rival = fire[frame];
        } else {
            *player = fire[frame];
        }
    }
}

void quickdraw_draw(void *context, bool new_page)
{
    portENTER_CRITICAL(&round_lock);
    round_t snapshot = round_state;
    portEXIT_CRITICAL(&round_lock);
    if (snapshot.phase == DRAW_SIGNAL) {
        draw_signal();
        return;
    }
    if (snapshot.phase == WAITING) {
        return;
    }

    bool initial = new_page || !painted.valid || painted.panel != panel;
    if (panel != DUEL) {
        if (initial) {
            draw_panel(&snapshot);
        }
        painted.valid = true;
        painted.panel = panel;
        return;
    }
    if (initial) {
        quickdraw_landscape(0, 0, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    }
    if (snapshot.phase == UNAVAILABLE) {
        ui_line(24, 56, 192, snapshot.save_error ? "기록 저장 오류" : "Timing unavailable", SAND, DUSK);
        return;
    }
    duel_pose_t player, rival;
    poses(&snapshot, frame_at(&snapshot, esp_timer_get_time()), &player, &rival);
    if (initial || player != painted.player) {
        quickdraw_fighter(false, 0, player);
    }
    if (initial || rival != painted.rival || snapshot.opponent != painted.opponent) {
        quickdraw_fighter(true, snapshot.opponent, rival);
    }
    if (snapshot.phase == COUNTDOWN && (initial || painted.phase != COUNTDOWN || snapshot.digit != painted.digit)) {
        char digit[] = "   3   ";
        digit[3] = '0' + snapshot.digit;
        ESP_ERROR_CHECK(display_text_scaled(SIGNAL_X, SIGNAL_Y, digit, 2, AMBER, DUSK));
    } else if (snapshot.phase != COUNTDOWN && painted.digit != 0) {
        quickdraw_landscape(SIGNAL_X, SIGNAL_Y, SIGNAL_WIDTH, SIGNAL_HEIGHT);
    }
    if (initial || painted.phase != snapshot.phase || painted.result_at != snapshot.result_at) {
        draw_score(&snapshot);
        if (snapshot.phase == READY || snapshot.phase == RESULT) {
            draw_tabs();
        } else {
            quickdraw_landscape(0, 113, BOARD_LCD_WIDTH, 22);
        }
    }
    painted.valid = true;
    painted.phase = snapshot.phase;
    painted.digit = snapshot.phase == COUNTDOWN ? snapshot.digit : 0;
    painted.opponent = snapshot.opponent;
    painted.panel = panel;
    painted.result_at = snapshot.result_at;
    painted.player = player;
    painted.rival = rival;
}
