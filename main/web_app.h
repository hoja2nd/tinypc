#pragma once

#include "app.h"

extern const app_t web_app;

#if CONFIG_TINYPC_NETWORK_TESTS
bool web_app_test_queue_query(const char *query);
#endif
