#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t display_init(void);
esp_err_t display_set_brightness(uint8_t percent);
esp_err_t display_set_sleep(bool sleep, uint8_t brightness);
esp_err_t display_hold_backlight_off(void);
esp_err_t display_fill(int x, int y, int width, int height, uint16_t color);
esp_err_t display_image(int x, int y, int width, int height, const uint16_t *rgb565);
typedef void (*display_row_fn)(void *context, int x, int y, int width, uint16_t *rgb565);
esp_err_t display_draw_rows(int x, int y, int width, int height, display_row_fn render, void *context);
esp_err_t display_sprite(int x, int y, int width, int height, const uint16_t *rgb565, uint16_t transparent);
esp_err_t display_bitmap(int x, int y, int width, int height, const uint8_t *bits,
                         uint16_t color, uint16_t background);
esp_err_t display_text(int x, int y, const char *text, uint16_t color, uint16_t background);
esp_err_t display_text_scaled(int x, int y, const char *text, unsigned scale,
                              uint16_t color, uint16_t background);

// Draw one 16 px line and advance the text cursor. ASCII and modern Hangul use bitmap glyphs.
esp_err_t display_utf8_line(int x, int y, int width, const char **text, uint16_t color, uint16_t background);
esp_err_t display_ui_line(int x, int y, int width, const char **text, uint16_t color, uint16_t background);
const char *display_utf8_next_line(const char *text, int width);
const char *display_ui_next_line(const char *text, int width);
