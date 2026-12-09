#pragma once

#include <stdbool.h>
#include "button_gesture.h"

typedef enum {
    APP_KEEP,
    APP_REDRAW,
    APP_REDRAW_PAGE,
    APP_CLOSE,
} app_action_t;

typedef struct {
    const char *name;
    void (*open)(void *context);
    void (*close)(void *context);
    app_action_t (*input)(void *context, button_event_t event);
    void (*draw)(void *context, bool new_page);
    bool button_lifecycle;
    bool private_input;
} app_t;
