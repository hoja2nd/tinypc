#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t display_init(void);
esp_err_t display_set_brightness(uint8_t percent);
esp_err_t display_set_sleep(bool sleep, uint8_t brightness);
esp_err_t display_hold_backlight_off(void);
esp_err_t display_fill(int x, int y, int width, int height, uint16_t color);
esp_err_t display_text(int x, int y, const char *text, uint16_t color, uint16_t background);
esp_err_t display_text_scaled(int x, int y, const char *text, unsigned scale,
                              uint16_t color, uint16_t background);
