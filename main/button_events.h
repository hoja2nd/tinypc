#pragma once

#include "button_gesture.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

esp_err_t button_events_start(void);
button_event_t button_events_wait(TickType_t timeout);
bool button_events_notify_app(void);
bool button_events_notify_network(void);
void button_events_fast_hold(bool enabled);
