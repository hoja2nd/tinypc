#include "button_gesture.h"

#include "buttons.h"

static const int64_t hold_us = 350000;
static const int64_t extended_us = 1400000;

static button_event_t hold_event(button_gesture_t *gesture, int64_t duration, bool held)
{
    if (!gesture->doom && duration >= extended_us && (gesture->keys == BUTTON_LEFT || gesture->keys == BUTTON_BOTH) &&
        !gesture->extended_sent && (held || !gesture->hold_sent)) {
        gesture->extended_sent = true;
        gesture->hold_sent = true;
        return gesture->keys == BUTTON_LEFT ? BUTTON_EVENT_LEFT_EXTENDED : BUTTON_EVENT_BOTH_EXTENDED;
    }
    int64_t threshold = hold_us;
    if (gesture->doom) threshold = gesture->keys == BUTTON_BOTH ? 500000 : 300000;
    if (!gesture->hold_sent && duration >= threshold) {
        gesture->hold_sent = true;
        if (gesture->keys == BUTTON_BOTH) {
            return BUTTON_EVENT_BOTH_HOLD;
        }
        return gesture->keys == BUTTON_LEFT ? BUTTON_EVENT_LEFT_HOLD : BUTTON_EVENT_RIGHT_HOLD;
    }
    return BUTTON_EVENT_NONE;
}

static button_event_t finish(button_gesture_t *gesture, uint8_t next, int64_t now_us, int64_t release_us)
{
    button_event_t event = hold_event(gesture, release_us - gesture->started_us, false);
    if (event == BUTTON_EVENT_NONE && !gesture->hold_sent) {
        event = gesture->keys == BUTTON_BOTH ? BUTTON_EVENT_BOTH_TAP :
            gesture->keys == BUTTON_LEFT ? BUTTON_EVENT_LEFT_TAP : BUTTON_EVENT_RIGHT_TAP;
    }
    *gesture = (button_gesture_t){.keys = next, .started_us = now_us};
    return event;
}

button_event_t button_gesture_update(button_gesture_t *gesture, uint8_t pressed, int64_t now_us)
{
    if (gesture->keys == 0) {
        *gesture = (button_gesture_t){.keys = pressed, .started_us = now_us};
        return BUTTON_EVENT_NONE;
    }

    if (gesture->keys == BUTTON_BOTH || gesture->released_us != 0) {
        if (pressed == gesture->keys && gesture->released_us == 0) {
            return hold_event(gesture, now_us - gesture->started_us, true);
        }
        if (gesture->released_us == 0) {
            gesture->released_us = now_us;
        }
        return pressed == 0 ? finish(gesture, 0, now_us, gesture->released_us) : BUTTON_EVENT_NONE;
    }

    if (pressed == gesture->keys) {
        return hold_event(gesture, now_us - gesture->started_us, true);
    }
    if (pressed == BUTTON_BOTH && !gesture->hold_sent) {
        *gesture = (button_gesture_t){.keys = BUTTON_BOTH, .started_us = now_us};
        return BUTTON_EVENT_NONE;
    }
    if (pressed != 0 && gesture->hold_sent) {
        // A committed single-button hold cannot also become a chord.
        gesture->released_us = now_us;
        return BUTTON_EVENT_NONE;
    }
    return finish(gesture, pressed, now_us, now_us);
}

button_event_t button_gesture_doom(button_gesture_t *gesture, uint8_t pressed, uint8_t raw,
                                   int64_t now_us, uint8_t *held)
{
    // A pending release or second contact inhibits a hold immediately. Wait
    // for debounce to confirm the edge before committing a tap or a chord.
    *held = 0;
    if (pressed == gesture->keys && raw != pressed) return BUTTON_EVENT_NONE;
    button_event_t event = button_gesture_update(gesture, pressed, now_us);
    gesture->doom = gesture->keys != 0;
    if (gesture->hold_sent && !gesture->released_us && raw == pressed && pressed != BUTTON_BOTH)
        *held = pressed;
    return event;
}
