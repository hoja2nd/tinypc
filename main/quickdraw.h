#pragma once

#include "app.h"

void quickdraw_open(void *context);
void quickdraw_close(void *context);
app_action_t quickdraw_input(void *context, button_event_t event);
void quickdraw_draw(void *context, bool new_page);
