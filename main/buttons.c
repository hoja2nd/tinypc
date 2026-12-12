#include "buttons.h"

#include <stdbool.h>
#include "board.h"
#include "driver/gpio.h"
#include "esp_timer.h"

static const gpio_num_t pins[] = {BOARD_BUTTON_LEFT, BOARD_BUTTON_RIGHT};
static const int64_t debounce_us = 25000;

static struct {
    bool level;
    bool candidate;
    int64_t changed_at;
} input[2];

esp_err_t buttons_init(void)
{
    const gpio_config_t config = {
        .pin_bit_mask = (1ULL << BOARD_BUTTON_LEFT) | (1ULL << BOARD_BUTTON_RIGHT),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t result = gpio_config(&config);
    if (result != ESP_OK) {
        return result;
    }

    // GPIO35 has no internal pull resistor. Sample the board's native levels.
    int64_t now = esp_timer_get_time();
    for (unsigned i = 0; i < 2; ++i) {
        input[i].level = gpio_get_level(pins[i]);
        input[i].candidate = input[i].level;
        input[i].changed_at = now;
    }
    return ESP_OK;
}

uint8_t buttons_sample(void)
{
    uint8_t high_levels = 0;
    int64_t now = esp_timer_get_time();
    for (unsigned i = 0; i < 2; ++i) {
        bool level = gpio_get_level(pins[i]);
        if (level != input[i].candidate) {
            input[i].candidate = level;
            input[i].changed_at = now;
        }
        if (now - input[i].changed_at >= debounce_us) {
            input[i].level = input[i].candidate;
        }
        high_levels |= (uint8_t)(input[i].level << i);
    }
    return high_levels;
}

uint8_t buttons_raw_pressed(void)
{
    return (input[0].candidate ? 0 : BUTTON_LEFT) | (input[1].candidate ? 0 : BUTTON_RIGHT);
}

int64_t buttons_edge_us(uint8_t changed)
{
    if (changed == BUTTON_LEFT) return input[0].changed_at;
    if (changed == BUTTON_RIGHT) return input[1].changed_at;
    return input[0].changed_at > input[1].changed_at ? input[0].changed_at : input[1].changed_at;
}
