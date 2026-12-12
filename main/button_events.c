#include "button_events.h"
#include <stdatomic.h>

#include "buttons.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

enum { QUEUE_LENGTH = 32 };

static QueueHandle_t events;
#ifdef CONFIG_TINYPC_DOOM
static atomic_bool doom_mode;
// The panel can take longer than a simulation tic. Keep the actual time of
// level changes so catch-up tics don't all see the last sample in a frame.
enum { HISTORY = 16 };
typedef struct {
    uint32_t us;
    uint8_t level;
    bool onset;
} hold_change_t;
static struct {
    hold_change_t changes[HISTORY];
    unsigned head, count;
    uint8_t sampled, simulated;
} holds;
static portMUX_TYPE hold_lock = portMUX_INITIALIZER_UNLOCKED;

void button_events_doom(bool enabled)
{
    portENTER_CRITICAL(&hold_lock);
    holds.head = holds.count = holds.sampled = holds.simulated = 0;
    atomic_store(&doom_mode, enabled);
    portEXIT_CRITICAL(&hold_lock);
}

static void sample_hold(uint8_t level, button_event_t event, uint32_t now)
{
    portENTER_CRITICAL(&hold_lock);
    if (level != holds.sampled && atomic_load(&doom_mode)) {
        if (holds.count == HISTORY) {
            // Fail closed if the consumer has stopped for an extended time.
            holds.head = holds.count = holds.simulated = 0;
        }
        bool onset = event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD;
        holds.changes[(holds.head + holds.count) % HISTORY] = (hold_change_t){now, level, onset};
        holds.sampled = level;
        holds.count++;
    }
    portEXIT_CRITICAL(&hold_lock);
}

uint8_t button_events_doom_held(uint32_t tic_us)
{
    uint8_t onset = 0;
    portENTER_CRITICAL(&hold_lock);
    while (holds.count) {
        hold_change_t change = holds.changes[holds.head];
        if ((int32_t)(tic_us - change.us) < 0) break;
        holds.head = (holds.head + 1) % HISTORY;
        holds.count--;
        holds.simulated = change.level;
        if (change.onset) onset = change.level;
    }
    // A hold that began and ended within this 1/35 s window contributes
    // exactly its initial command. A release always ends repetition.
    uint8_t level = holds.simulated ? holds.simulated : onset;
    portEXIT_CRITICAL(&hold_lock);
    return level;
}

#ifdef CONFIG_TINYPC_DOOM_TEST
void button_events_doom_test(void)
{
    button_events_doom(true);
    // Consume both edges after a simulated blocked frame, including wraparound.
    uint32_t start = UINT32_MAX - 5000;
    sample_hold(BUTTON_RIGHT, BUTTON_EVENT_RIGHT_HOLD, start);
    sample_hold(0, BUTTON_EVENT_NONE, start + 10000);
    assert(!button_events_doom_held(start - 1));
    assert(button_events_doom_held(start + 20000) == BUTTON_RIGHT);
    assert(!button_events_doom_held(start + 48571));
    sample_hold(BUTTON_LEFT, BUTTON_EVENT_LEFT_HOLD, 100000);
    sample_hold(0, BUTTON_EVENT_NONE, 300000);
    for (int i = 0; i < 7; ++i)
        assert(button_events_doom_held(101000 + i*28571) == BUTTON_LEFT);
    assert(!button_events_doom_held(301000));
    button_events_doom(false);
}
#endif
#endif

static StaticQueue_t queue;
static uint8_t queue_storage[QUEUE_LENGTH * sizeof(button_event_t)];

static void send_event(button_event_t event)
{
    if (xQueueSend(events, &event, portMAX_DELAY) != pdTRUE) {
        ESP_LOGW("buttons", "Input event failed");
    }
}

static void poll_buttons(void *context)
{
    button_gesture_t gesture = {0};
    TickType_t wake = xTaskGetTickCount();
    // A button already down at boot is released before navigation starts.
    while (buttons_sample() != BUTTON_BOTH) {
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(5));
    }

    for (;;) {
        uint8_t pressed = buttons_sample() ^ BUTTON_BOTH;
        uint8_t previous = gesture.keys;
        int64_t now = esp_timer_get_time();
        button_event_t event;
#ifdef CONFIG_TINYPC_DOOM
        bool doom = atomic_load(&doom_mode);
        if (gesture.doom || (doom && !previous)) {
            // Measure a confirmed edge from its first sample, not 25 ms later.
            // Never start or continue a hold during release/chord debounce.
            uint8_t raw = buttons_raw_pressed();
            int64_t edge = pressed != previous ? buttons_edge_us(pressed ^ previous) : now;
            uint8_t active;
            event = button_gesture_doom(&gesture, pressed, raw, edge, &active);
            if (doom && (pressed || previous)) sample_hold(active, event, (uint32_t)now);
        } else
#endif
        {
            event = button_gesture_update(&gesture, pressed, now);
        }
        if (previous == 0 && gesture.keys != 0) {
            send_event(BUTTON_EVENT_PRESS);
        }
        if (event != BUTTON_EVENT_NONE) {
            send_event(event);
        }
        if (previous != 0 && gesture.keys == 0) {
            send_event(BUTTON_EVENT_RELEASE);
        } else if (previous != 0 && previous != BUTTON_BOTH && gesture.keys != BUTTON_BOTH && gesture.keys != previous) {
            // The sampled input went straight from one button to the other.
            send_event(BUTTON_EVENT_RELEASE);
            send_event(BUTTON_EVENT_PRESS);
        }
        vTaskDelayUntil(&wake, pdMS_TO_TICKS(5));
    }
}

esp_err_t button_events_start(void)
{
    esp_err_t result = buttons_init();
    if (result != ESP_OK) {
        return result;
    }
    events = xQueueCreateStatic(QUEUE_LENGTH, sizeof(button_event_t), queue_storage, &queue);
    if (events == NULL || xTaskCreate(poll_buttons, "buttons", 2048, NULL, tskIDLE_PRIORITY + 2, NULL) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

button_event_t button_events_wait(TickType_t timeout)
{
    button_event_t event = BUTTON_EVENT_NONE;
    xQueueReceive(events, &event, timeout);
    return event;
}

static bool notify(button_event_t update)
{
    // Preserve room for a physical press and release even under a burst of app updates.
    return uxQueueSpacesAvailable(events) > 4 && xQueueSend(events, &update, 0) == pdTRUE;
}

bool button_events_notify_app(void)
{
    return notify(BUTTON_EVENT_APP_UPDATE);
}

bool button_events_notify_network(void)
{
    return notify(BUTTON_EVENT_NETWORK_UPDATE);
}
