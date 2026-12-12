#pragma once

#include <stdint.h>
#include "esp_err.h"

enum {
    BUTTON_LEFT = 1 << 0,
    BUTTON_RIGHT = 1 << 1,
    BUTTON_BOTH = BUTTON_LEFT | BUTTON_RIGHT,
};

esp_err_t buttons_init(void);
uint8_t buttons_sample(void);
// Last raw contact state from buttons_sample(), for the polling task only.
uint8_t buttons_raw_pressed(void);
int64_t buttons_edge_us(uint8_t changed);
