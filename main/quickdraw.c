#include "quickdraw.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "board.h"
#include "button_events.h"
#include "display.h"
#include "driver/gpio.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "quickdraw_scene.h"
#include "storage.h"
#include "ui.h"

enum {
    SECOND_US = 1000000, OUTLAW_US = 1000, PRACTICE_LIMIT_US = 5000000,
    IDLE_STEP_US = 200000, RESULT_STEP_US = 85000, RESULT_LAST_FRAME = 4,
    SIGNAL_X = 78, SIGNAL_Y = 52, SIGNAL_WIDTH = 84, SIGNAL_HEIGHT = 16,
    DUSK = 0x2945, AMBER = 0xff0b, SAND = 0xff19, RUST = 0x9167,
};

typedef enum { READY, COUNTDOWN, DRAW_SIGNAL, WAITING, RESULT, UNAVAILABLE } phase_t;
typedef enum { EARLY, DRAWN, OUTDRAWN, TIMEOUT } outcome_t;

typedef struct {
    phase_t phase;
    outcome_t outcome;
    int digit;
    bool outlaw;
    bool running;
    bool armed;
    bool shot_release_handled;
    int64_t countdown_end;
    int64_t shot_us;
    int64_t signal_us;
    int64_t reaction_us;
    int64_t result_at;
    uint32_t best_us;
} round_t;

static const char *TAG = "quickdraw";
static const char *const best_file = "quickdraw-practice.v1";
static portMUX_TYPE round_lock = portMUX_INITIALIZER_UNLOCKED;
static round_t round_state;
static TaskHandle_t worker;
static StaticSemaphore_t stopped_storage;
static SemaphoreHandle_t stopped;
static bool owns_gpio_service;
static bool shot_handler_installed;
static bool outlaw_selected;

static struct {
    bool valid;
    phase_t phase;
    int digit;
    bool outlaw;
    bool selected;
    int64_t result_at;
    uint32_t best;
    duel_pose_t player;
    duel_pose_t rival;
} painted;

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
        int64_t limit = round_state.outlaw ? OUTLAW_US : PRACTICE_LIMIT_US;
        if (round_state.shot_us != 0) {
            int64_t reaction = round_state.shot_us - round_state.signal_us;
            if (reaction < 0) {
                finish_round(EARLY, 0, now);
            } else if (reaction >= limit) {
                finish_round(round_state.outlaw ? OUTDRAWN : TIMEOUT, reaction, now);
            } else {
                finish_round(DRAWN, reaction, now);
            }
            return true;
        }
        if (now - round_state.signal_us >= limit) {
            finish_round(round_state.outlaw ? OUTDRAWN : TIMEOUT, 0, now);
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
    if (round->phase == RESULT && round->outcome != TIMEOUT) {
        int frame = (now - round->result_at) / RESULT_STEP_US;
        return frame > RESULT_LAST_FRAME ? RESULT_LAST_FRAME : frame;
    }
    return RESULT_LAST_FRAME;
}

static void play_rounds(void *context)
{
    uint32_t best = 0;
    size_t size;
    if (storage_read(best_file, &best, sizeof(best), &size) != ESP_OK || size != sizeof(best) || best > PRACTICE_LIMIT_US) {
        best = 0;
    }
    portENTER_CRITICAL(&round_lock);
    round_state.best_us = best;
    portEXIT_CRITICAL(&round_lock);

    bool redraw = best != 0;
    int last_frame = -1;
    phase_t last_phase = UNAVAILABLE;
    for (;;) {
        portENTER_CRITICAL(&round_lock);
        if (!round_state.running) {
            portEXIT_CRITICAL(&round_lock);
            break;
        }
        bool changed = update_round(esp_timer_get_time());
        round_t snapshot = round_state;
        bool record = changed && snapshot.phase == RESULT && snapshot.outcome == DRAWN && !snapshot.outlaw &&
            snapshot.reaction_us > 0 && (best == 0 || snapshot.reaction_us < best);
        if (record) {
            best = snapshot.reaction_us;
            round_state.best_us = best;
        }
        portEXIT_CRITICAL(&round_lock);

        int frame = frame_at(&snapshot, esp_timer_get_time());
        redraw |= changed || ((snapshot.phase == READY || snapshot.phase == RESULT) &&
            (snapshot.phase != last_phase || frame != last_frame));
        last_phase = snapshot.phase;
        last_frame = frame;
        if (redraw && button_events_notify_app()) {
            redraw = false;
        }
        if (changed && snapshot.phase == RESULT) {
            ESP_LOGI(TAG, "RESULT outcome=%u reaction_us=%" PRId64 " left_edge_us=%" PRId64 " signal_us=%" PRId64,
                     snapshot.outcome, snapshot.reaction_us, snapshot.shot_us, snapshot.signal_us);
        }
        if (record) {
            esp_err_t result = storage_replace(best_file, &best, sizeof(best));
            ESP_LOGI(TAG, "PRACTICE_BEST us=%" PRIu32 " storage=%s", best, esp_err_to_name(result));
        }
        TickType_t wait = pdMS_TO_TICKS(5);
        if (snapshot.phase == READY) {
            wait = pdMS_TO_TICKS(100);
        } else if (snapshot.phase == RESULT) {
            wait = frame < RESULT_LAST_FRAME ? pdMS_TO_TICKS(20) : portMAX_DELAY;
        }
        ulTaskNotifyTake(pdTRUE, redraw ? pdMS_TO_TICKS(5) : wait);
    }
    xSemaphoreGive(stopped);
    vTaskDelete(NULL);
}

void quickdraw_open(void *context)
{
    outlaw_selected = false;
    painted.valid = false;
    round_state = (round_t){.phase = READY, .running = true};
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
        return APP_CLOSE;
    }
    portENTER_CRITICAL(&round_lock);
    phase_t phase = round_state.phase;
    bool redraw = false;
    bool left = event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_LEFT_EXTENDED;
    if (left && round_state.shot_us != 0 && !round_state.shot_release_handled) {
        round_state.shot_release_handled = true;
        portEXIT_CRITICAL(&round_lock);
        return APP_KEEP;
    }
    if (phase == READY || phase == RESULT) {
        if (event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_RIGHT_TAP) {
            outlaw_selected = !outlaw_selected;
            redraw = true;
        } else if (event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD || event == BUTTON_EVENT_LEFT_EXTENDED) {
            round_state = (round_t){
                .phase = COUNTDOWN, .digit = 3, .outlaw = outlaw_selected, .running = true, .armed = true,
                .countdown_end = esp_timer_get_time() + 3 * SECOND_US, .best_us = round_state.best_us,
            };
            redraw = true;
        }
    }
    portEXIT_CRITICAL(&round_lock);
    if (phase != UNAVAILABLE && redraw) {
        xTaskNotifyGive(worker);
        return APP_REDRAW;
    }
    return APP_KEEP;
}

static void draw_signal(void)
{
    // Only the signal transfer contributes to the reaction epoch. The GPIO ISR
    // continues timestamping edges even while the LCD transfer is in progress.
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

static void draw_modes(void)
{
    ESP_ERROR_CHECK(display_fill(0, 113, BOARD_LCD_WIDTH, 22, DUSK));
    const char *const choices[] = {"Free draw", "Outlaw drill"};
    for (unsigned i = 0; i < 2; ++i) {
        uint16_t color = i == (unsigned)outlaw_selected ? RUST : DUSK;
        int x = 4 + i * 118;
        ESP_ERROR_CHECK(display_fill(x, 114, 114, 20, color));
        ui_line(x + 8, 116, 98, choices[i], SAND, color);
    }
}

static void draw_score(const round_t *round)
{
    quickdraw_landscape(0, 0, BOARD_LCD_WIDTH, 36);
    if (round->phase == READY && round->best_us) {
        char best[22];
        snprintf(best, sizeof(best), "Best %" PRIu32 ".%03" PRIu32 " ms", round->best_us / 1000, round->best_us % 1000);
        int width = strlen(best) * 8;
        ui_line((BOARD_LCD_WIDTH - width) / 2, 8, width, best, SAND, DUSK);
    }
    if (round->phase != RESULT) {
        return;
    }
    static const char *const outcomes[] = {"False start", "Clean draw", "Outdrawn", "Time expired"};
    const char *title = round->outlaw && round->outcome == DRAWN ? "You win" : outcomes[round->outcome];
    int width = strlen(title) * 12;
    ESP_ERROR_CHECK(display_text_scaled((BOARD_LCD_WIDTH - width) / 2, 2, title, 2, AMBER, DUSK));
    char you[21] = "You --";
    if (round->outcome != EARLY && round->shot_us) {
        uint32_t us = round->reaction_us;
        snprintf(you, sizeof(you), "You %" PRIu32 ".%03" PRIu32 " ms", us / 1000, us % 1000);
    }
    bool rival_timed = round->outlaw && round->outcome != EARLY;
    ui_line(4, 19, 115, you, SAND, DUSK);
    ui_line(121, 19, 115, rival_timed ? "Rival 1.000 ms" : "Rival --", SAND, DUSK);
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
        if (round->outcome == DRAWN) {
            *player = fire[frame];
            *rival = fall[frame];
        } else if (round->outcome == OUTDRAWN) {
            *player = fall[frame];
            *rival = fire[frame];
        } else if (round->outcome == EARLY) {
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

    bool initial = new_page || !painted.valid;
    if (initial) {
        quickdraw_landscape(0, 0, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT);
    }
    if (snapshot.phase == UNAVAILABLE) {
        ui_line(24, 56, 192, "Timing unavailable", SAND, DUSK);
        return;
    }

    bool outlaw = snapshot.phase == READY ? outlaw_selected : snapshot.outlaw;
    duel_pose_t player, rival;
    poses(&snapshot, frame_at(&snapshot, esp_timer_get_time()), &player, &rival);
    if (initial || player != painted.player) {
        quickdraw_fighter(false, false, player);
    }
    if (initial || rival != painted.rival || outlaw != painted.outlaw) {
        quickdraw_fighter(true, outlaw, rival);
    }
    if (snapshot.phase == COUNTDOWN && (initial || painted.phase != COUNTDOWN || snapshot.digit != painted.digit)) {
        char digit[] = "   3   ";
        digit[3] = '0' + snapshot.digit;
        ESP_ERROR_CHECK(display_text_scaled(SIGNAL_X, SIGNAL_Y, digit, 2, AMBER, DUSK));
    } else if (snapshot.phase != COUNTDOWN && painted.digit != 0) {
        quickdraw_landscape(SIGNAL_X, SIGNAL_Y, SIGNAL_WIDTH, SIGNAL_HEIGHT);
    }
    if (initial || painted.phase != snapshot.phase || painted.result_at != snapshot.result_at || painted.best != snapshot.best_us) {
        draw_score(&snapshot);
    }
    if (snapshot.phase == READY || snapshot.phase == RESULT) {
        if (initial || painted.phase != snapshot.phase || painted.selected != outlaw_selected) {
            draw_modes();
        }
    } else if (painted.phase == READY || painted.phase == RESULT) {
        quickdraw_landscape(0, 113, BOARD_LCD_WIDTH, 22);
    }
    painted.valid = true;
    painted.phase = snapshot.phase;
    painted.digit = snapshot.phase == COUNTDOWN ? snapshot.digit : 0;
    painted.outlaw = outlaw;
    painted.selected = outlaw_selected;
    painted.result_at = snapshot.result_at;
    painted.best = snapshot.best_us;
    painted.player = player;
    painted.rival = rival;
}
