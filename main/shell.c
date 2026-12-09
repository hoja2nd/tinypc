#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include "board.h"
#include "button_events.h"
#include "driver/rtc_io.h"
#include "display.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_sleep.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "text_editor.h"

enum {
    BG = 0x1083, PANEL = 0x2126, SELECTED = 0x1acc, TEXT = 0xffff, MUTED = 0xb5f7,
    ACCENT = 0x6ef5, MARGIN = 8, BODY_WIDTH = BOARD_LCD_WIDTH - 2 * MARGIN,
    DEFAULT_BRIGHTNESS = 100, MIN_BRIGHTNESS = 10, BRIGHTNESS_STEP = 10,
};

typedef enum { HOME, EDITOR, EDITOR_MENU, SUBMITTED, SETTINGS, SETTING_EDIT, SYSTEM_INFO } view_t;
typedef enum { BRIGHTNESS, SCREEN_TIMEOUT, SETTINGS_COUNT } setting_t;

static const uint16_t timeout_seconds[] = {0, 15, 30, 60, 120, 300};
enum { TIMEOUT_COUNT = sizeof(timeout_seconds) / sizeof(timeout_seconds[0]) };

typedef struct {
    view_t view;
    unsigned home_choice;
    unsigned editor_choice;
    setting_t setting;
    uint8_t brightness;
    uint8_t timeout_index;
    uint8_t preview;
    const char *notice;
    text_editor_t editor;
    nvs_handle_t settings;
    bool storage_ready;
} shell_t;

static const char *TAG = "shell";
static const char *const view_names[] = {
    "HOME", "EDITOR", "EDITOR_MENU", "SUBMITTED", "SETTINGS", "SETTING_EDIT", "SYSTEM_INFO",
};
static const char *const event_names[] = {
    "none", "left_tap", "right_tap", "both_tap", "left_hold", "right_hold", "both_hold",
    "left_extended", "both_extended", "press",
};
static const char *const home_items[] = {"Text input", "Settings", "System info"};
static const char *const editor_items[] = {"Submit", "Keep editing", "Cancel input"};
static const char *const settings_items[] = {"Brightness", "Screen timeout"};

static bool brightness_valid(uint8_t brightness)
{
    return brightness >= MIN_BRIGHTNESS && brightness <= 100 && brightness % BRIGHTNESS_STEP == 0;
}

static void load_settings(shell_t *shell)
{
    shell->brightness = DEFAULT_BRIGHTNESS;
    esp_err_t result = nvs_flash_init_partition("tinypc_nvs");
    if (result == ESP_OK) {
        result = nvs_open_from_partition("tinypc_nvs", "settings", NVS_READWRITE, &shell->settings);
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "SETTINGS_ERROR %s", esp_err_to_name(result));
        return;
    }
    shell->storage_ready = true;

    // Store brightness and timeout together, with timeout in seconds above the low byte.
    uint32_t stored;
    result = nvs_get_u32(shell->settings, "display_v1", &stored);
    if (result == ESP_OK) {
        if (brightness_valid((uint8_t)stored)) {
            shell->brightness = (uint8_t)stored;
        }
        for (unsigned index = 0; index < TIMEOUT_COUNT; ++index) {
            if (timeout_seconds[index] == (stored >> 8)) {
                shell->timeout_index = index;
                break;
            }
        }
    } else if (result == ESP_ERR_NVS_NOT_FOUND) {
        uint8_t legacy_brightness;
        if (nvs_get_u8(shell->settings, "brightness", &legacy_brightness) == ESP_OK && brightness_valid(legacy_brightness)) {
            shell->brightness = legacy_brightness;
        }
    } else {
        ESP_LOGW(TAG, "SETTINGS_READ_ERROR %s", esp_err_to_name(result));
    }
    ESP_LOGI(TAG, "SETTINGS_LOADED brightness=%u timeout=%u", shell->brightness, timeout_seconds[shell->timeout_index]);
}

static bool save_setting(shell_t *shell)
{
    if (!shell->storage_ready) {
        return false;
    }
    uint8_t brightness = shell->setting == BRIGHTNESS ? shell->preview : shell->brightness;
    uint8_t timeout = shell->setting == SCREEN_TIMEOUT ? shell->preview : shell->timeout_index;
    if (shell->brightness == brightness && shell->timeout_index == timeout) {
        return true;
    }
    uint32_t stored = ((uint32_t)timeout_seconds[timeout] << 8) | brightness;
    esp_err_t result = nvs_set_u32(shell->settings, "display_v1", stored);
    if (result == ESP_OK) {
        result = nvs_commit(shell->settings);
    }
    if (result != ESP_OK) {
        ESP_LOGE(TAG, "SETTINGS_WRITE_ERROR %s", esp_err_to_name(result));
        return false;
    }
    shell->brightness = brightness;
    shell->timeout_index = timeout;
    ESP_LOGI(TAG, "SETTINGS_SAVED brightness=%u timeout=%u", brightness, timeout_seconds[timeout]);
    return true;
}

static void clear_body(int y, int height)
{
    ESP_ERROR_CHECK(display_fill(MARGIN, y, BODY_WIDTH, height, BG));
}

static void line(int y, const char *message, uint16_t ink)
{
    ESP_ERROR_CHECK(display_text(MARGIN, y, message, ink, BG));
}

static void header(const char *title)
{
    ESP_ERROR_CHECK(display_fill(0, 0, BOARD_LCD_WIDTH, 25, PANEL));
    ESP_ERROR_CHECK(display_text_scaled(MARGIN, 5, title, 2, TEXT, PANEL));
}

static void draw_menu(const char *const items[3], unsigned selected)
{
    for (unsigned item = 0; item < 3; ++item) {
        int y = 30 + item * 24;
        uint16_t background = item == selected ? SELECTED : PANEL;
        ESP_ERROR_CHECK(display_fill(MARGIN, y, BODY_WIDTH, 21, background));
        ESP_ERROR_CHECK(display_text(MARGIN + 7, y + 7, items[item], TEXT, background));
    }
}

static void draw_editor(const shell_t *shell)
{
    const text_editor_t *editor = &shell->editor;
    const char *mode = editor->symbols ? "123 and symbols" : (editor->uppercase ? "Uppercase" : "Lowercase");
    clear_body(31, 28);
    line(31, mode, ACCENT);
    const char *preview = editor->text;
    if (editor->length > 35) {
        preview += editor->length - 35;
    }
    char current[37];
    snprintf(current, sizeof(current), "%.35s_", preview);
    line(45, current, TEXT);

    const char *choices = text_editor_candidates(editor);
    int left = text_editor_left_count(editor);
    char group[14];
    ESP_ERROR_CHECK(display_fill(MARGIN, 60, 108, 24, PANEL));
    ESP_ERROR_CHECK(display_fill(124, 60, 108, 24, PANEL));
    ESP_ERROR_CHECK(display_text(13, 64, "L", ACCENT, PANEL));
    snprintf(group, sizeof(group), "%.*s", left, choices);
    ESP_ERROR_CHECK(display_text(13, 74, group, TEXT, PANEL));
    ESP_ERROR_CHECK(display_text(129, 64, "R", ACCENT, PANEL));
    snprintf(group, sizeof(group), "%.*s", editor->count - left, choices + left);
    ESP_ERROR_CHECK(display_text(129, 74, group, TEXT, PANEL));

    clear_body(89, 8);
    line(89, shell->notice ? shell->notice : "Tap L/R: choose a group", ACCENT);
    line(99, "Hold L/R: undo / space", MUTED);
    line(109, "Both tap: mode   Both hold: case", MUTED);
    line(119, "Hold L 1.4s at full group: finish", MUTED);
}

static void setting_value(char value[12], setting_t setting, uint8_t option)
{
    if (setting == BRIGHTNESS) {
        snprintf(value, 12, "%u%%", option);
    } else if (option == 0) {
        snprintf(value, 12, "Off");
    } else if (timeout_seconds[option] < 60) {
        snprintf(value, 12, "%u sec", timeout_seconds[option]);
    } else {
        snprintf(value, 12, "%u min", timeout_seconds[option] / 60);
    }
}

static void draw_settings(const shell_t *shell)
{
    for (unsigned row = 0; row < SETTINGS_COUNT; ++row) {
        int y = 34 + row * 30;
        uint16_t background = row == shell->setting ? SELECTED : PANEL;
        char value[12];
        setting_value(value, row, row == BRIGHTNESS ? shell->brightness : shell->timeout_index);
        ESP_ERROR_CHECK(display_fill(MARGIN, y, BODY_WIDTH, 26, background));
        ESP_ERROR_CHECK(display_text(15, y + 9, settings_items[row], TEXT, background));
        ESP_ERROR_CHECK(display_text(177, y + 9, value, ACCENT, background));
    }
    clear_body(94, 8);
    if (shell->notice) {
        line(94, shell->notice, ACCENT);
    }
    line(109, "L: down   R: up   Hold: edit", MUTED);
    line(121, "Both: back", MUTED);
}

static void draw_setting_edit(const shell_t *shell)
{
    char value[12];
    setting_value(value, shell->setting, shell->preview);
    clear_body(50, 45);
    ESP_ERROR_CHECK(display_text_scaled(MARGIN, 55, value, 2, ACCENT, BG));
    if (shell->setting == BRIGHTNESS) {
        ESP_ERROR_CHECK(display_fill(70, 59, 160, 7, PANEL));
        ESP_ERROR_CHECK(display_fill(70, 59, shell->preview * 160 / 100, 7, ACCENT));
    }
    if (shell->notice) {
        line(88, shell->notice, ACCENT);
    }
    line(109, "L/R: adjust   Hold either: save", MUTED);
    line(121, "Both tap: cancel   Both hold: home", MUTED);
}

static void draw_system_info(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t size;
    ESP_ERROR_CHECK(esp_flash_get_physical_size(NULL, &size));
    char message[38];
    snprintf(message, sizeof(message), "ESP32 rev %u.%u   Cores %u", chip.revision / 100, chip.revision % 100, chip.cores);
    line(39, message, TEXT);
    snprintf(message, sizeof(message), "Flash: %" PRIu32 " MiB", size / (1024 * 1024));
    line(54, message, TEXT);
    snprintf(message, sizeof(message), "Free heap: %u B", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    line(69, message, TEXT);
    line(121, "Both: back", MUTED);
}

static void render(const shell_t *shell, bool new_view)
{
    static const char *const titles[] = {"TinyPC", "Text input", "Finish input", "Submitted", "Settings", "", "System info"};
    if (new_view) {
        ESP_ERROR_CHECK(display_fill(0, 25, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT - 25, BG));
        header(shell->view == SETTING_EDIT ? settings_items[shell->setting] : titles[shell->view]);
    }

    switch (shell->view) {
    case HOME:
        draw_menu(home_items, shell->home_choice);
        line(103, "L: down   R: up   Hold: open", MUTED);
        line(113, "Both tap: screen off", MUTED);
        line(123, "Both hold 1.4s: power off", MUTED);
        break;
    case EDITOR:
        draw_editor(shell);
        break;
    case EDITOR_MENU:
        draw_menu(editor_items, shell->editor_choice);
        line(121, "L: down   R: up   Hold: select", MUTED);
        break;
    case SUBMITTED:
        if (shell->editor.length == 0) {
            line(40, "Empty text", MUTED);
        } else {
            char first[37];
            snprintf(first, sizeof(first), "%.36s", shell->editor.text);
            line(40, first, TEXT);
            if (shell->editor.length > 36) {
                line(55, shell->editor.text + 36, TEXT);
            }
        }
        line(121, "Both: home", MUTED);
        break;
    case SETTINGS:
        draw_settings(shell);
        break;
    case SETTING_EDIT:
        draw_setting_edit(shell);
        break;
    case SYSTEM_INFO:
        draw_system_info();
        break;
    }
}

static bool select_event(button_event_t event)
{
    return event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD || event == BUTTON_EVENT_LEFT_EXTENDED;
}

static unsigned move_choice(unsigned choice, button_event_t event, unsigned count)
{
    if (event == BUTTON_EVENT_LEFT_TAP) {
        return (choice + 1) % count;
    }
    if (event == BUTTON_EVENT_RIGHT_TAP) {
        return (choice + count - 1) % count;
    }
    return choice;
}

static void use_editor(shell_t *shell, button_event_t event)
{
    bool accepted = true;
    switch (event) {
    case BUTTON_EVENT_LEFT_TAP:
    case BUTTON_EVENT_RIGHT_TAP:
        accepted = text_editor_pick(&shell->editor, event == BUTTON_EVENT_RIGHT_TAP);
        break;
    case BUTTON_EVENT_LEFT_EXTENDED:
        if (text_editor_is_root(&shell->editor)) {
            shell->editor_choice = 0;
            shell->view = EDITOR_MENU;
            break;
        }
        text_editor_undo(&shell->editor);
        break;
    case BUTTON_EVENT_LEFT_HOLD:
        text_editor_undo(&shell->editor);
        break;
    case BUTTON_EVENT_RIGHT_HOLD:
        accepted = text_editor_space(&shell->editor);
        break;
    case BUTTON_EVENT_BOTH_TAP:
        text_editor_toggle_symbols(&shell->editor);
        break;
    case BUTTON_EVENT_BOTH_HOLD:
    case BUTTON_EVENT_BOTH_EXTENDED:
        text_editor_toggle_case(&shell->editor);
        break;
    case BUTTON_EVENT_PRESS:
    case BUTTON_EVENT_NONE:
        break;
    }
    if (!accepted) {
        shell->notice = "Text is full";
    }
    ESP_LOGI(TAG, "EDITOR mode=%s length=%u candidates=%u", shell->editor.symbols ? "symbols" :
             (shell->editor.uppercase ? "upper" : "lower"), shell->editor.length, shell->editor.count);
}

static void dispatch(shell_t *shell, button_event_t event)
{
    shell->notice = NULL;
    bool both = event == BUTTON_EVENT_BOTH_TAP || event == BUTTON_EVENT_BOTH_HOLD;
    switch (shell->view) {
    case HOME:
        shell->home_choice = move_choice(shell->home_choice, event, 3);
        if (select_event(event)) {
            static const view_t targets[] = {EDITOR, SETTINGS, SYSTEM_INFO};
            shell->view = targets[shell->home_choice];
            if (shell->view == EDITOR) {
                text_editor_start(&shell->editor);
            } else if (shell->view == SETTINGS) {
                shell->setting = BRIGHTNESS;
            }
        }
        break;
    case EDITOR:
        use_editor(shell, event);
        break;
    case EDITOR_MENU:
        shell->editor_choice = move_choice(shell->editor_choice, event, 3);
        if (event == BUTTON_EVENT_BOTH_TAP) {
            shell->view = EDITOR;
        } else if (event == BUTTON_EVENT_BOTH_HOLD) {
            shell->view = HOME;
        } else if (select_event(event)) {
            static const view_t targets[] = {SUBMITTED, EDITOR, HOME};
            shell->view = targets[shell->editor_choice];
            if (shell->view == SUBMITTED) {
                ESP_LOGI(TAG, "TEXT_SUBMITTED length=%u", shell->editor.length);
            }
        }
        break;
    case SETTINGS:
        if (both) {
            shell->view = HOME;
        } else if (select_event(event)) {
            shell->preview = shell->setting == BRIGHTNESS ? shell->brightness : shell->timeout_index;
            shell->view = SETTING_EDIT;
        } else {
            shell->setting = move_choice(shell->setting, event, SETTINGS_COUNT);
        }
        break;
    case SETTING_EDIT:
        if (both) {
            ESP_ERROR_CHECK(display_set_brightness(shell->brightness));
            shell->view = event == BUTTON_EVENT_BOTH_TAP ? SETTINGS : HOME;
        } else if (select_event(event)) {
            if (save_setting(shell)) {
                shell->notice = "Saved";
                shell->view = SETTINGS;
            } else {
                shell->notice = "Could not save";
            }
        } else if (shell->setting == SCREEN_TIMEOUT) {
            unsigned step = event == BUTTON_EVENT_RIGHT_TAP ? 1 : TIMEOUT_COUNT - 1;
            shell->preview = (shell->preview + step) % TIMEOUT_COUNT;
        } else {
            int delta = event == BUTTON_EVENT_LEFT_TAP ? -BRIGHTNESS_STEP : BRIGHTNESS_STEP;
            int next = shell->preview + delta;
            if (next >= MIN_BRIGHTNESS && next <= 100) {
                shell->preview = (uint8_t)next;
                ESP_ERROR_CHECK(display_set_brightness(shell->preview));
                ESP_LOGI(TAG, "BRIGHTNESS_PREVIEW %u", shell->preview);
            }
        }
        break;
    case SYSTEM_INFO:
    case SUBMITTED:
        if (both) {
            shell->view = HOME;
        }
        break;
    }
}

static void log_view(view_t view)
{
    unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI(TAG, "VIEW %s heap=%u minimum=%u largest=%u", view_names[view],
             (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps),
             (unsigned)heap_caps_get_largest_free_block(caps));
}

void app_main(void)
{
    shell_t shell = {.view = HOME};
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0) {
        ESP_ERROR_CHECK(rtc_gpio_deinit(BOARD_BUTTON_RIGHT));
        ESP_LOGI(TAG, "POWER_WAKE gpio=%u", BOARD_BUTTON_RIGHT);
    }
    load_settings(&shell);
    ESP_ERROR_CHECK(display_init());
    ESP_ERROR_CHECK(display_set_brightness(shell.brightness));
    ESP_ERROR_CHECK(button_events_start());
    render(&shell, true);
    log_view(shell.view);

    bool screen_asleep = false;
    bool pressed = false;
    bool wake_press = false;
    for (;;) {
        uint16_t seconds = timeout_seconds[shell.timeout_index];
        TickType_t timeout = portMAX_DELAY;
        if (seconds != 0 && !screen_asleep && !pressed) {
            timeout = pdMS_TO_TICKS((uint32_t)seconds * 1000);
        }
        button_event_t event = button_events_wait(timeout);
        if (event == BUTTON_EVENT_NONE) {
            ESP_ERROR_CHECK(display_set_sleep(true, 0));
            screen_asleep = true;
            ESP_LOGI(TAG, "SCREEN_SLEEP source=idle timeout=%u", seconds);
            continue;
        }
        if (event == BUTTON_EVENT_PRESS) {
            pressed = true;
            if (screen_asleep) {
                uint8_t brightness = shell.view == SETTING_EDIT && shell.setting == BRIGHTNESS ? shell.preview : shell.brightness;
                ESP_ERROR_CHECK(display_set_sleep(false, brightness));
                screen_asleep = false;
                wake_press = true;
                ESP_LOGI(TAG, "SCREEN_WAKE view=%s", view_names[shell.view]);
            }
            continue;
        }
        pressed = false;
        if (wake_press) {
            wake_press = false;
            continue;
        }

        ESP_LOGI(TAG, "INPUT %s", event_names[event]);
        if (shell.view == HOME && event == BUTTON_EVENT_BOTH_TAP) {
            ESP_ERROR_CHECK(display_set_sleep(true, 0));
            screen_asleep = true;
            ESP_LOGI(TAG, "SCREEN_SLEEP source=buttons");
            continue;
        }
        if (shell.view == HOME && event == BUTTON_EVENT_BOTH_EXTENDED) {
            ESP_ERROR_CHECK(esp_sleep_enable_ext0_wakeup(BOARD_BUTTON_RIGHT, 0));
            ESP_ERROR_CHECK(display_set_sleep(true, 0));
            ESP_ERROR_CHECK(display_hold_backlight_off());
            ESP_LOGI(TAG, "POWER_OFF deep sleep, wake GPIO%u", BOARD_BUTTON_RIGHT);
            esp_deep_sleep_start();
        }
        if (event == BUTTON_EVENT_BOTH_EXTENDED) {
            event = BUTTON_EVENT_BOTH_HOLD;
        }

        view_t previous = shell.view;
        dispatch(&shell, event);
        render(&shell, shell.view != previous);
        if (shell.view != previous) {
            log_view(shell.view);
        }
    }
}
