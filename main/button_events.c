#include "button_events.h"

#include "buttons.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

enum { QUEUE_LENGTH = 32 };

static QueueHandle_t events;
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
        button_event_t event = button_gesture_update(&gesture, pressed, esp_timer_get_time());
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

bool button_events_notify_app(void)
{
    const button_event_t update = BUTTON_EVENT_APP_UPDATE;
    // Preserve room for a physical press and release even under a burst of app updates.
    return uxQueueSpacesAvailable(events) > 4 && xQueueSend(events, &update, 0) == pdTRUE;
}
