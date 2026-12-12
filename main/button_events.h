#pragma once

#include "button_gesture.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"

esp_err_t button_events_start(void);
button_event_t button_events_wait(TickType_t timeout);
bool button_events_notify_app(void);
bool button_events_notify_network(void);
#ifdef CONFIG_TINYPC_DOOM
void button_events_doom(bool enabled);
uint8_t button_events_doom_held(uint32_t tic_us);
#ifdef CONFIG_TINYPC_DOOM_TEST
void button_events_doom_test(void);
#endif
#endif
