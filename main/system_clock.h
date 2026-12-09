#pragma once

#include <stdbool.h>
#include <time.h>

void system_clock_init(void);
void system_clock_network(bool connected);
bool system_clock_local(struct tm *local);
