#pragma once
#include "app.h"
#include "text_editor.h"
#include <assert.h>

void weather_test_run(void);
void test_input_screen(const app_t *app, text_editor_t *editor, bool masked);
void test_web_inputs(void);
void test_wifi_input(void);
void test_easymsg_input(void);
