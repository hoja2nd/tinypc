#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include "board.h"
#include "buttons.h"
#include "display.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "nvs_flash.h"

enum { BLACK = 0x0000, WHITE = 0xffff, RED = 0xf800, GREEN = 0x07e0, BLUE = 0x001f };

static const char *TAG = "bringup";
static const char *storage_partition = "tinypc_nvs";

static esp_err_t check_persistence(void)
{
    esp_err_t result = nvs_flash_init_partition(storage_partition);
    if (result != ESP_OK) {
        return result;
    }
    nvs_handle_t handle;
    result = nvs_open_from_partition(storage_partition, "bringup", NVS_READWRITE, &handle);
    if (result != ESP_OK) {
        return result;
    }

    uint32_t marker;
    result = nvs_get_u32(handle, "marker", &marker);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        marker = esp_random();
        result = nvs_set_u32(handle, "marker", marker);
        if (result == ESP_OK) {
            result = nvs_commit(handle);
        }
        if (result == ESP_OK) {
            ESP_LOGI(TAG, "NVS_STORED marker=%08" PRIx32, marker);
        }
    } else if (result == ESP_OK) {
        ESP_LOGI(TAG, "NVS_PERSISTED marker=%08" PRIx32, marker);
    }
    nvs_close(handle);
    return result;
}

static void draw_pattern(void)
{
    ESP_ERROR_CHECK(display_fill(0, 0, BOARD_LCD_WIDTH, 1, WHITE));
    ESP_ERROR_CHECK(display_fill(0, BOARD_LCD_HEIGHT - 1, BOARD_LCD_WIDTH, 1, WHITE));
    ESP_ERROR_CHECK(display_fill(0, 0, 1, BOARD_LCD_HEIGHT, WHITE));
    ESP_ERROR_CHECK(display_fill(BOARD_LCD_WIDTH - 1, 0, 1, BOARD_LCD_HEIGHT, WHITE));
    ESP_ERROR_CHECK(display_text(4, 4, "1", WHITE, BLACK));
    ESP_ERROR_CHECK(display_text(230, 4, "2", WHITE, BLACK));
    ESP_ERROR_CHECK(display_text(4, 123, "3", WHITE, BLACK));
    ESP_ERROR_CHECK(display_text(230, 123, "4", WHITE, BLACK));
    ESP_ERROR_CHECK(display_text(57, 17, "TINYPC DISPLAY TEST", WHITE, BLACK));

    ESP_ERROR_CHECK(display_fill(16, 34, 64, 22, RED));
    ESP_ERROR_CHECK(display_fill(88, 34, 64, 22, GREEN));
    ESP_ERROR_CHECK(display_fill(160, 34, 64, 22, BLUE));
    ESP_ERROR_CHECK(display_text(39, 61, "RED", WHITE, BLACK));
    ESP_ERROR_CHECK(display_text(105, 61, "GREEN", WHITE, BLACK));
    ESP_ERROR_CHECK(display_text(180, 61, "BLUE", WHITE, BLACK));
}

static void draw_button(unsigned pin, int y, bool level, unsigned edges)
{
    char line[32];
    snprintf(line, sizeof(line), "GPIO%-2u  %s  EDGES:%5u", pin, level ? "HIGH" : "LOW ", edges);
    ESP_ERROR_CHECK(display_text(55, y, line, WHITE, BLACK));
}

void app_main(void)
{
    esp_chip_info_t info;
    esp_chip_info(&info);
    uint32_t flash_bytes;
    ESP_ERROR_CHECK(esp_flash_get_physical_size(NULL, &flash_bytes));
    ESP_LOGI(TAG, "ESP32 rev=%u cores=%u flash=%" PRIu32 " reset=%d",
             info.revision, info.cores, flash_bytes, esp_reset_reason());

    ESP_ERROR_CHECK(buttons_init());
    esp_err_t result = check_persistence();
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "NVS_TEST_ERROR %s", esp_err_to_name(result));
    }

    result = display_init();
    bool lcd_ready = result == ESP_OK;
    if (lcd_ready) {
        draw_pattern();
        ESP_ERROR_CHECK(display_set_brightness(100));
        ESP_LOGI(TAG, "LCD_PATTERN_SENT 240x135, visual check required");
    } else {
        ESP_LOGE(TAG, "LCD_INIT_ERROR %s", esp_err_to_name(result));
    }

    ESP_LOGI(TAG, "HEAP internal_8bit free=%u minimum=%u largest=%u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    uint8_t levels = buttons_sample();
    ESP_LOGI(TAG, "BUTTONS_IDLE gpio0=%u gpio35=%u", !!(levels & BUTTON_LEFT), !!(levels & BUTTON_RIGHT));
    unsigned edges0 = 0;
    unsigned edges35 = 0;
    if (lcd_ready) {
        draw_button(0, 83, levels & BUTTON_LEFT, edges0);
        draw_button(35, 99, levels & BUTTON_RIGHT, edges35);
    }

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(5));
        uint8_t next_levels = buttons_sample();
        uint8_t changed = levels ^ next_levels;
        levels = next_levels;
        if (changed & BUTTON_LEFT) {
            bool high = levels & BUTTON_LEFT;
            ESP_LOGI(TAG, "BUTTON_EDGE gpio=0 level=%u edges=%u", high, ++edges0);
            if (lcd_ready) {
                draw_button(0, 83, high, edges0);
            }
        }
        if (changed & BUTTON_RIGHT) {
            bool high = levels & BUTTON_RIGHT;
            ESP_LOGI(TAG, "BUTTON_EDGE gpio=35 level=%u edges=%u", high, ++edges35);
            if (lcd_ready) {
                draw_button(35, 99, high, edges35);
            }
        }
    }
}
