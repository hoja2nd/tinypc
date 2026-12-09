#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    BUTTON_EVENT_NONE,
    BUTTON_EVENT_LEFT_TAP,
    BUTTON_EVENT_RIGHT_TAP,
    BUTTON_EVENT_BOTH_TAP,
    BUTTON_EVENT_LEFT_HOLD,
    BUTTON_EVENT_RIGHT_HOLD,
    BUTTON_EVENT_BOTH_HOLD,
    BUTTON_EVENT_LEFT_EXTENDED,
    BUTTON_EVENT_BOTH_EXTENDED,
    BUTTON_EVENT_PRESS,
} button_event_t;

typedef struct {
    uint8_t keys;
    int64_t started_us;
    int64_t chord_duration_us;
    bool chord_released;
} button_gesture_t;

button_event_t button_gesture_update(button_gesture_t *gesture, uint8_t pressed, int64_t now_us);
