#include "quickdraw.h"

#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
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
#include "storage.h"

enum {
    BACKGROUND = 0x2964, CARD = 0x41a5, SELECTED = 0x8327, LIGHT = 0xfff2, YELLOW = 0xfda6,
    SIGNAL_ORANGE = 0xfba0, SECOND_US = 1000000, OUTLAW_US = 1000, PRACTICE_LIMIT_US = 5000000,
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

static void finish_round(outcome_t outcome, int64_t reaction)
{
    round_state.phase = RESULT;
    round_state.outcome = outcome;
    round_state.reaction_us = reaction;
    round_state.armed = false;
}

static bool update_round(int64_t now)
{
    if (round_state.phase == COUNTDOWN) {
        if (round_state.shot_us != 0) {
            finish_round(EARLY, 0);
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
                finish_round(EARLY, 0);
            } else if (reaction >= limit) {
                finish_round(round_state.outlaw ? OUTDRAWN : TIMEOUT, reaction);
            } else {
                finish_round(DRAWN, reaction);
            }
            return true;
        }
        if (now - round_state.signal_us >= limit) {
            finish_round(round_state.outlaw ? OUTDRAWN : TIMEOUT, 0);
            return true;
        }
    }
    return false;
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

        redraw |= changed;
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
        TickType_t wait = snapshot.phase == READY || snapshot.phase == RESULT ? portMAX_DELAY : pdMS_TO_TICKS(5);
        ulTaskNotifyTake(pdTRUE, redraw ? pdMS_TO_TICKS(5) : wait);
    }
    xSemaphoreGive(stopped);
    vTaskDelete(NULL);
}

void quickdraw_open(void *context)
{
    outlaw_selected = false;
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

static void text(int x, int y, const char *line, uint16_t ink)
{
    ESP_ERROR_CHECK(display_text(x, y, line, ink, BACKGROUND));
}

void quickdraw_draw(void *context, bool new_page)
{
    portENTER_CRITICAL(&round_lock);
    round_t snapshot = round_state;
    portEXIT_CRITICAL(&round_lock);

    if (new_page) {
        ESP_ERROR_CHECK(display_fill(0, 0, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT, BACKGROUND));
        ESP_ERROR_CHECK(display_text_scaled(8, 7, "Quickdraw", 2, LIGHT, BACKGROUND));
        text(8, 109, "Left: fire   Both: back", LIGHT);
        text(8, 122, "L/R: choose   Hold: start", LIGHT);
    }
    ESP_ERROR_CHECK(display_fill(8, 29, 224, 72, BACKGROUND));
    if (snapshot.phase == READY || snapshot.phase == RESULT) {
        uint16_t practice = outlaw_selected ? CARD : SELECTED;
        uint16_t outlaw = outlaw_selected ? SELECTED : CARD;
        ESP_ERROR_CHECK(display_fill(8, 29, 224, 16, practice));
        ESP_ERROR_CHECK(display_fill(8, 49, 224, 16, outlaw));
        ESP_ERROR_CHECK(display_text(13, 33, "Free draw", LIGHT, practice));
        ESP_ERROR_CHECK(display_text(13, 53, "Outlaw drill - 1 ms", LIGHT, outlaw));

        char summary[37];
        if (snapshot.phase == RESULT && snapshot.outcome == DRAWN) {
            snprintf(summary, sizeof(summary), "Drawn in %" PRId64 ".%03" PRId64 " ms", snapshot.reaction_us / 1000, snapshot.reaction_us % 1000);
            text(8, 73, summary, YELLOW);
        } else if (snapshot.phase == RESULT) {
            static const char *const outcomes[] = {"Too early", "", "Outdrawn", "Time expired"};
            text(8, 73, outcomes[snapshot.outcome], YELLOW);
        } else {
            text(8, 73, "Wait for DRAW", LIGHT);
        }
        if (snapshot.best_us) {
            snprintf(summary, sizeof(summary), "Best practice: %" PRIu32 " ms", snapshot.best_us / 1000);
            text(8, 88, summary, LIGHT);
        }
    } else if (snapshot.phase == COUNTDOWN) {
        char countdown[] = {(char)('0' + snapshot.digit), '\0'};
        ESP_ERROR_CHECK(display_text_scaled(114, 56, countdown, 2, YELLOW, BACKGROUND));
    } else if (snapshot.phase == DRAW_SIGNAL || snapshot.phase == WAITING) {
        int64_t before = esp_timer_get_time();
        ESP_ERROR_CHECK(display_fill(76, 51, 88, 29, SIGNAL_ORANGE));
        ESP_ERROR_CHECK(display_text_scaled(96, 58, "DRAW", 2, 0, SIGNAL_ORANGE));
        int64_t after = esp_timer_get_time();
        bool acknowledge = false;
        portENTER_CRITICAL(&round_lock);
        if (round_state.phase == DRAW_SIGNAL) {
            round_state.signal_us = after;
            round_state.phase = WAITING;
            acknowledge = true;
        }
        portEXIT_CRITICAL(&round_lock);
        if (acknowledge) {
            xTaskNotifyGive(worker);
            ESP_LOGI(TAG, "DRAW_TRANSFER us=%" PRId64, after - before);
        }
    } else {
        text(8, 54, "Input timing unavailable", LIGHT);
    }
}
