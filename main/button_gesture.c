#include "button_gesture.h"

#include "buttons.h"

// Initial timings from the spec and the draft text-submit gesture.
static const int64_t hold_us = 350000;
static const int64_t extended_us = 1400000;

button_event_t button_gesture_update(button_gesture_t *gesture, uint8_t pressed, int64_t now_us)
{
    if (gesture->keys == BUTTON_BOTH) {
        if (pressed != BUTTON_BOTH && !gesture->chord_released) {
            gesture->chord_duration_us = now_us - gesture->started_us;
            gesture->chord_released = true;
        }
        if (pressed != 0) {
            return BUTTON_EVENT_NONE;
        }
        gesture->keys = 0;
        if (gesture->chord_duration_us >= extended_us) {
            return BUTTON_EVENT_BOTH_EXTENDED;
        }
        return gesture->chord_duration_us >= hold_us ? BUTTON_EVENT_BOTH_HOLD : BUTTON_EVENT_BOTH_TAP;
    }

    if (pressed == gesture->keys) {
        return BUTTON_EVENT_NONE;
    }

    uint8_t previous = gesture->keys;
    int64_t duration = now_us - gesture->started_us;
    gesture->keys = pressed;
    gesture->started_us = now_us;
    gesture->chord_released = false;

    if (pressed == BUTTON_BOTH || previous == 0) {
        return BUTTON_EVENT_NONE;
    }
    if (previous == BUTTON_LEFT) {
        if (duration >= extended_us) {
            return BUTTON_EVENT_LEFT_EXTENDED;
        }
        return duration >= hold_us ? BUTTON_EVENT_LEFT_HOLD : BUTTON_EVENT_LEFT_TAP;
    }
    return duration >= hold_us ? BUTTON_EVENT_RIGHT_HOLD : BUTTON_EVENT_RIGHT_TAP;
}
