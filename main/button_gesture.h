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
    BUTTON_EVENT_RELEASE,
    BUTTON_EVENT_APP_UPDATE,
    BUTTON_EVENT_NETWORK_UPDATE,
} button_event_t;

typedef struct {
    uint8_t keys;
    int64_t started_us;
    int64_t released_us;
    bool hold_sent;
    bool extended_sent;
    bool fast_hold;
} button_gesture_t;

button_event_t button_gesture_update(button_gesture_t *gesture, uint8_t pressed, int64_t now_us);
