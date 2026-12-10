#include <assert.h>
#include <string.h>
#include "board.h"
#include "buttons.h"
#include "button_gesture.h"
#include "display.h"
#include "esp_check.h"
#include "esp_flash.h"
#include "esp_ota_ops.h"
#include "input_history.h"
#include "storage.h"
#include "utf8.h"

static const char *TAG = "platform-test";

static void test_storage(void)
{
    const esp_partition_t *app = esp_ota_get_running_partition();
    assert(app && strcmp(app->label, "app2") == 0 && app->address == 0x400000);
    uint32_t size;
    ESP_ERROR_CHECK(esp_flash_get_size(NULL, &size));
    assert(size == 0x1000000);
    size_t total;
    size_t free_bytes;
    ESP_ERROR_CHECK(storage_space(&total, &free_bytes));
    assert(total == 0x900000 && free_bytes < total);

    static const char *const name = "platform-test.v1";
    static const char first[] = "TinyPC platform test";
    static const char marker[] = "TinyPC platform test committed";
    char data[sizeof(marker)];
    size_t read_size;
    esp_err_t read_result = storage_read(name, data, sizeof(data), &read_size);
    if (read_result == ESP_ERR_NOT_FOUND) {
        ESP_ERROR_CHECK(storage_replace(name, first, sizeof(first)));
        ESP_ERROR_CHECK(storage_read(name, data, sizeof(data), &read_size));
    } else {
        ESP_ERROR_CHECK(read_result);
    }
    if (read_size == sizeof(first) && memcmp(data, first, sizeof(first)) == 0) {
        ESP_ERROR_CHECK(storage_replace(name, marker, sizeof(marker)));
        ESP_LOGI(TAG, "STORAGE_REPLACED");
    } else {
        assert(read_size == sizeof(marker) && memcmp(data, marker, sizeof(marker)) == 0);
        ESP_LOGI(TAG, "STORAGE_PERSISTED");
    }
    assert(storage_read(name, data, sizeof(data) - 1, &read_size) == ESP_ERR_INVALID_SIZE);
    ESP_ERROR_CHECK(storage_read(name, data, sizeof(data), &read_size));
    assert(read_size == sizeof(marker) && memcmp(data, marker, sizeof(marker)) == 0);
}

static void test_text(void)
{
    text_editor_t editor;
    text_editor_start(&editor);
    for (unsigned char index = 0; index < 5; ++index) {
        assert(text_editor_pick(&editor, false));
    }
    assert(strcmp(editor.text, "a") == 0);
    text_editor_set_mode(&editor, TEXT_SYMBOLS);
    for (unsigned index = 0; index < 5; ++index) {
        assert(text_editor_pick(&editor, false));
    }
    assert(strcmp(editor.text, "a0") == 0);
    for (unsigned index = editor.length; index < TEXT_EDITOR_LIMIT; ++index) {
        assert(text_editor_space(&editor));
    }
    assert(!text_editor_space(&editor) && editor.length == TEXT_EDITOR_LIMIT);
    assert(text_editor_set(&editor, "a한글"));
    char masked[5];
    text_editor_preview(&editor, true, masked, sizeof(masked));
    assert(strcmp(masked, "***") == 0);
    text_editor_undo(&editor);
    assert(strcmp(editor.text, "a한") == 0);
    assert(!text_editor_set(&editor, "\xED\xA0\x80"));

    assert(text_editor_handle(&editor, BUTTON_EVENT_PRESS) == TEXT_INPUT_KEEP);
    assert(text_editor_handle(&editor, BUTTON_EVENT_LEFT_HOLD) == TEXT_INPUT_REDRAW);
    assert(strcmp(editor.text, "a한") == 0);
    assert(text_editor_handle(&editor, BUTTON_EVENT_LEFT_EXTENDED) == TEXT_INPUT_FINISH);
    assert(text_editor_handle(&editor, BUTTON_EVENT_RELEASE) == TEXT_INPUT_KEEP);
    assert(strcmp(editor.text, "a한") == 0);
    text_editor_handle(&editor, BUTTON_EVENT_PRESS);
    text_editor_handle(&editor, BUTTON_EVENT_LEFT_HOLD);
    assert(strcmp(editor.text, "a한") == 0);
    assert(text_editor_handle(&editor, BUTTON_EVENT_RELEASE) == TEXT_INPUT_REDRAW);
    assert(strcmp(editor.text, "a") == 0);
    ESP_LOGI(TAG, "EDITOR_FINISH_KEEPS_TEXT_PASS");
    assert(text_editor_handle(&editor, BUTTON_EVENT_BOTH_HOLD) == TEXT_INPUT_REDRAW && editor.mode_menu);
    assert(text_editor_handle(&editor, BUTTON_EVENT_BOTH_EXTENDED) == TEXT_INPUT_KEEP);
    assert(text_editor_handle(&editor, BUTTON_EVENT_RELEASE) == TEXT_INPUT_KEEP);
    assert(text_editor_handle(&editor, BUTTON_EVENT_RIGHT_TAP) == TEXT_INPUT_REDRAW);
    assert(text_editor_handle(&editor, BUTTON_EVENT_RIGHT_HOLD) == TEXT_INPUT_REDRAW);
    assert(editor.mode == TEXT_UPPER && !editor.mode_menu && strcmp(editor.text, "a") == 0);
    assert(text_editor_handle(&editor, BUTTON_EVENT_BOTH_TAP) == TEXT_INPUT_BACK);
    assert(strcmp(editor.text, "a") == 0);
    ESP_LOGI(TAG, "EDITOR_CHORD_MODE_AND_DRAFT_PASS");

    static char suggestions[URL_SUGGESTION_COUNT][TEXT_EDITOR_LIMIT + 1];
    assert(input_url_suggestions("ht", suggestions) == 2 && strcmp(suggestions[0], "https://") == 0);
    assert(input_url_suggestions("https://example", suggestions) == 3 &&
           strcmp(suggestions[0], "https://example.com") == 0);
    assert(input_url_suggestions("text with spaces", suggestions) == 0);
    ESP_LOGI(TAG, "EDITOR_256_MASK_UTF8_URL_PASS");
}

static void test_buttons(void)
{
    button_gesture_t gesture = {0};
    assert(button_gesture_update(&gesture, BUTTON_LEFT, 1000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&gesture, 0, 101000) == BUTTON_EVENT_LEFT_TAP);
    assert(button_gesture_update(&gesture, BUTTON_RIGHT, 301000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&gesture, BUTTON_RIGHT, 651000) == BUTTON_EVENT_RIGHT_HOLD);
    assert(button_gesture_update(&gesture, BUTTON_RIGHT, 701000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&gesture, 0, 750000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&gesture, BUTTON_LEFT, 800000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&gesture, BUTTON_BOTH, 825000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&gesture, BUTTON_RIGHT, 1025000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&gesture, 0, 1225000) == BUTTON_EVENT_BOTH_TAP);
    assert(button_gesture_update(&gesture, BUTTON_LEFT, 1300000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&gesture, BUTTON_LEFT, 1650000) == BUTTON_EVENT_LEFT_HOLD);
    assert(button_gesture_update(&gesture, BUTTON_LEFT, 2700000) == BUTTON_EVENT_LEFT_EXTENDED);
    assert(button_gesture_update(&gesture, 0, 2810000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&gesture, BUTTON_BOTH, 3000000) == BUTTON_EVENT_NONE);
    assert(button_gesture_update(&gesture, BUTTON_BOTH, 3350000) == BUTTON_EVENT_BOTH_HOLD);
    assert(button_gesture_update(&gesture, BUTTON_BOTH, 4400000) == BUTTON_EVENT_BOTH_EXTENDED);
    assert(button_gesture_update(&gesture, 0, 4490000) == BUTTON_EVENT_NONE);
    ESP_LOGI(TAG, "BUTTON_GESTURES_PASS");
}

void platform_test_run(uint8_t brightness)
{
    test_storage();
    test_text();
    test_buttons();

    const char *label = "UTF-8 한글";
    ESP_ERROR_CHECK(display_utf8_line(8, 20, 220, &label, 0xffff, 0));
    assert(*label == '\0');
    static const uint16_t pixels[] = {0xf800, 0x07e0, 0x001f, 0xffff};
    static const uint8_t bits[] = {0x80, 0x40};
    ESP_ERROR_CHECK(display_image(-1, 46, 2, 2, pixels));
    ESP_ERROR_CHECK(display_sprite(30, 46, 2, 2, pixels, 0xf800));
    ESP_ERROR_CHECK(display_bitmap(40, 46, 2, 2, bits, 0xffff, 0));
    ESP_ERROR_CHECK(display_set_sleep(true, 0));
    ESP_ERROR_CHECK(display_set_sleep(false, brightness));
    ESP_LOGI(TAG, "GRAPHICS_AND_DISPLAY_SLEEP_PASS");
}
