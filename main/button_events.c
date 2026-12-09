#include "button_events.h"

#include "buttons.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

enum { QUEUE_LENGTH = 12 };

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
        bool first_press = pressed != 0 && gesture.keys == 0;
        button_event_t event = button_gesture_update(&gesture, pressed, esp_timer_get_time());
        if (first_press) {
            send_event(BUTTON_EVENT_PRESS);
        }
        if (event != BUTTON_EVENT_NONE) {
            send_event(event);
            if (gesture.keys != 0) {
                // The sampled input went straight from one button to the other.
                send_event(BUTTON_EVENT_PRESS);
            }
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
