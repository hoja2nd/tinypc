#pragma once

#include "app.h"

extern const app_t web_app;

#if CONFIG_TINYPC_NETWORK_TESTS
bool web_app_test_queue_query(const char *query);
bool web_app_test_queue_flow(void);
bool web_app_test_take_flow(void);
void web_app_test_start_flow(void);
bool web_app_test_step_flow(void);
void web_app_test_finish_flow(void);
bool web_app_test_flow_done(void);
#endif
