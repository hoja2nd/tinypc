#pragma once

#include "app.h"

#ifdef __cplusplus
extern "C" {
#endif

void chess_app_open(void *context);
void chess_app_close(void *context);
app_action_t chess_app_input(void *context, button_event_t event);
void chess_app_draw(void *context, bool new_page);
void chess_app_test(void);

#ifdef __cplusplus
}
#endif
