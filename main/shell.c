#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "app.h"
#include "board.h"
#include "button_events.h"
#include "chess_app.h"
#include "driver/rtc_io.h"
#include "display.h"
#include "esp_app_format.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_sleep.h"
#include "esp_timer.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "quickdraw.h"
#include "storage.h"
#include "text_editor.h"
#include "ui.h"
#ifdef CONFIG_TINYPC_DOOM
#include "doom/doom_app.h"
#endif
#ifdef CONFIG_TINYPC_NETWORKING
#include "easymsg_app.h"
#include "system_clock.h"
#include "web_app.h"
#include "web_document.h"
#include "wifi_app.h"
#include "wifi_service.h"
#include "weather.h"
#endif

enum {
    MARGIN = UI_MARGIN, BODY_WIDTH = BOARD_LCD_WIDTH - 2 * MARGIN,
    DEFAULT_BRIGHTNESS = 100, MIN_BRIGHTNESS = 10, BRIGHTNESS_STEP = 10,
};

typedef enum { HOME, SETTINGS, SETTING_EDIT, SYSTEM_INFO, CONTROLS } view_t;
typedef enum { BRIGHTNESS, SCREEN_TIMEOUT, SHOW_CONTROLS, LANGUAGE, INPUT_METHOD, SETTINGS_COUNT } setting_t;

static const uint16_t timeout_seconds[] = {0, 15, 30, 60, 120, 300};
enum { TIMEOUT_COUNT = sizeof(timeout_seconds) / sizeof(timeout_seconds[0]) };

typedef struct {
    view_t view;
    const app_t *active_app;
    unsigned home_choice;
    unsigned game_choice;
    unsigned controls_page;
    setting_t setting;
    uint8_t brightness;
    uint8_t timeout_index;
    uint8_t preview;
    const char *notice;
    nvs_handle_t settings;
    bool storage_ready;
    bool games_open;
} shell_t;

static const char *TAG = "shell";
#ifdef CONFIG_TINYPC_PLATFORM_TESTS
void platform_test_run(uint8_t brightness);
void quickdraw_rank_test(void);
#endif
#ifdef CONFIG_TINYPC_NETWORK_TESTS
void wifi_test_start(void);
void web_test_display(void);
void easymsg_test_packets(void);
void web_catalog_test(void);
void web_test_reading(void);
void web_app_test_menu(void);
void easymsg_app_test_history(void);
#endif
static const char *const view_names[] = {
    "HOME", "SETTINGS", "SETTING_EDIT", "SYSTEM_INFO", "CONTROLS",
};
static const char *const event_names[] = {
    "none", "left_tap", "right_tap", "both_tap", "left_hold", "right_hold", "both_hold",
    "left_extended", "both_extended", "press", "release", "app_update", "network_update",
};
static const char *const settings_items[] = {"Brightness", "Screen timeout", "Controls", "Language", "Input Method"};
static const char *const methods[] = {"Binary Selection", "Morse Code"};
static const char *const language_names[] = {"English", "한국어"};
#if CONFIG_TINYPC_PLATFORM_TESTS
static const char input_key[] = "input_test";
static const char *const language_key = "language_test";
#else
static const char input_key[] = "input_v1";
static const char *const language_key = "language_v1";
#endif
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
    uint8_t method;
    if (nvs_get_u8(shell->settings, input_key, &method) == ESP_OK && method < INPUT_METHOD_COUNT)
        text_set_input_method(method);
    ESP_LOGI(TAG, "INPUT_METHOD %s", methods[text_input_method()]);
    uint8_t stored_language;
    if (nvs_get_u8(shell->settings, language_key, &stored_language) == ESP_OK && stored_language < UI_LANGUAGE_COUNT) {
        ui_set_language((ui_language_t)stored_language);
    }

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
    ESP_LOGI(TAG, "SETTINGS_LOADED brightness=%u timeout=%u language=%s", shell->brightness,
             timeout_seconds[shell->timeout_index], ui_language() == UI_KOREAN ? "ko" : "en");
}

static bool save_setting(shell_t *shell)
{
    if (!shell->storage_ready) {
        return false;
    }
    if (shell->setting == INPUT_METHOD) {
        if (shell->preview == text_input_method()) return true;
        if (nvs_set_u8(shell->settings, input_key, shell->preview) != ESP_OK ||
            nvs_commit(shell->settings) != ESP_OK) return false;
        text_set_input_method(shell->preview);
        ESP_LOGI(TAG, "INPUT_METHOD_SAVED %s", methods[text_input_method()]);
        return true;
    }
    if (shell->setting == LANGUAGE) {
        if (shell->preview == ui_language()) {
            return true;
        }
        if (nvs_set_u8(shell->settings, language_key, shell->preview) != ESP_OK || nvs_commit(shell->settings) != ESP_OK) {
            return false;
        }
        ui_set_language((ui_language_t)shell->preview);
        ESP_LOGI(TAG, "LANGUAGE_SAVED %s", shell->preview == UI_KOREAN ? "ko" : "en");
        return true;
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
    ESP_ERROR_CHECK(display_fill(MARGIN, y, BODY_WIDTH, height, UI_BG));
}

static void line(int y, const char *message, uint16_t ink)
{
    ui_line(MARGIN, y, BODY_WIDTH, message, ink, UI_BG);
}

enum { MENU_ROWS = 5 };

static void draw_menu_row(unsigned row, const char *title, bool selected)
{
    ui_row(MARGIN, 27 + row * 21, BODY_WIDTH, 20, ui_tr(title), title && selected);
}

static void setting_value(char value[12], setting_t setting, uint8_t option)
{
    if (setting == BRIGHTNESS) {
        snprintf(value, 12, "%u%%", option);
    } else if (option == 0) {
        snprintf(value, 12, "%s", ui_tr("Off"));
    } else if (timeout_seconds[option] < 60) {
        snprintf(value, 12, ui_language() == UI_KOREAN ? "%u초" : "%u sec", timeout_seconds[option]);
    } else {
        snprintf(value, 12, ui_language() == UI_KOREAN ? "%u분" : "%u min", timeout_seconds[option] / 60);
    }
}

static void draw_settings(const shell_t *shell)
{
    for (unsigned row = 0; row < SETTINGS_COUNT; ++row) {
        int y = 25 + row * 19;
        uint16_t background = row == shell->setting ? UI_SELECTED : UI_BG;
        char value[12];
        ui_row(MARGIN, y, BODY_WIDTH, 18, ui_tr(settings_items[row]), row == shell->setting);
        if (row == INPUT_METHOD) {
            ui_line(157, y + 1, 75, ui_tr(text_input_method() == INPUT_MORSE ? "Morse" : "Binary"), UI_ACCENT, background);
        } else if (row == LANGUAGE) {
            ui_line(159, y + 2, 73, language_names[ui_language()], UI_ACCENT, background);
        } else if (row != SHOW_CONTROLS) {
            setting_value(value, row, row == BRIGHTNESS ? shell->brightness : shell->timeout_index);
            ui_line(170, y + 2, 62, value, UI_ACCENT, background);
        }
    }
    line(119, shell->notice ? ui_tr(shell->notice) : "", UI_ACCENT);
}

static void draw_setting_edit(const shell_t *shell)
{
    if (shell->setting == INPUT_METHOD) {
        for (unsigned i = 0; i < INPUT_METHOD_COUNT; ++i)
            ui_row(MARGIN, 27 + i*25, BODY_WIDTH, 24, ui_tr(methods[i]), i == shell->preview);
        line(117, shell->notice ? ui_tr(shell->notice) : "", UI_ACCENT);
        return;
    }
    if (shell->setting == LANGUAGE) {
        for (unsigned i = 0; i < UI_LANGUAGE_COUNT; ++i) {
            ui_row(MARGIN, 27 + i * 25, BODY_WIDTH, 24, language_names[i], i == shell->preview);
        }
        line(117, shell->notice ? ui_tr(shell->notice) : "", UI_ACCENT);
        return;
    }
    char value[12];
    setting_value(value, shell->setting, shell->preview);
    clear_body(45, 80);
    if (ui_language() == UI_KOREAN && shell->setting == SCREEN_TIMEOUT) {
        line(48, value, UI_ACCENT);
    } else {
        ESP_ERROR_CHECK(display_text_scaled(MARGIN, 48, value, 2, UI_ACCENT, UI_BG));
    }
    if (shell->setting == BRIGHTNESS) {
        ESP_ERROR_CHECK(display_fill(MARGIN, 87, BODY_WIDTH, 7, UI_PANEL));
        ESP_ERROR_CHECK(display_fill(MARGIN, 87, shell->preview * BODY_WIDTH / 100, 7, UI_ACCENT));
    }
    if (shell->notice) {
        line(108, ui_tr(shell->notice), UI_ACCENT);
    }
}

static const char *const controls[][6] = {
#ifdef CONFIG_TINYPC_DOOM
    {"DOOM", "Tap left/right  Turn 45 deg", "Left 300 ms  Walk", "Right 300 ms  Fire", "Tap both  Pause", "Both 500 ms  Next weapon"},
    {"DOOM", "Face doors to open", "Face switches to use", "Face exits straight on", "Hold after death  Retry", NULL},
#endif
    {"Navigation", "Tap left  Down / next", "Tap right  Up / previous", "Hold either  Open / select", "Tap both  Back", NULL},
    {"Home and power", "Tap both  Screen off", "Any button  Screen on", "Hold both 1.4 s  Power off", "Release both for deep sleep", "Right button  Wake"},
    {"Binary Selection", "Tap left/right  Pick group", "Hold left  Undo / delete", "Hold right  Space", "Tap both  Back; keeps draft", "Hold both  Input modes"},
    {"Finish text", "Start at the full group", "Hold left 1.4 s  Finish", "Release early  Delete", "Hold either to select a mode", NULL},
    {"Morse Code", "Tap left/right  Dot/dash", "Hold left  Confirm letter", "Hold right  Delete", "Tap both  Space", "Hold both  Input menu"},
    {"Morse Code", "No automatic confirmation", "Confirm before Submit", "Symbols  All punctuation", "Back  Leave editor", NULL},
#ifdef CONFIG_TINYPC_NETWORKING
    {"Weather", "Current  Tap for menu", "Forecast  Tap to page", "Hold either  Open / select", "Tap both  Back", "Hold both  Exit weather"},
#endif
    {"Settings", "Tap left/right  Adjust", "Hold either  Save", "Tap both  Cancel edit", "Hold both  Return home", NULL},
    {"Chess", "Tap left/right  Move focus", "Hold either  Confirm", "Tap both  Back one step", "Hold both  Leave chess", NULL},
    {"Quickdraw", "Tap left/right  Change tab", "Hold either  Start duel", "Left button  Fire", "Both buttons  Back", NULL},
    {"Web", "Search  Address or words", "Hold either  Page actions", "Tap left/right  Turn page", "Tap both  Back", NULL},
    {"EasyMsg", "Right  Read older", "Left  Scroll down", "Left at bottom  Type", "Hold both in chat  Retry", "Tap both  Back"},
};
enum { CONTROL_PAGES = sizeof(controls) / sizeof(controls[0]) };

static void draw_controls(unsigned page)
{
    line(27, ui_tr(controls[page][0]), UI_ACCENT);
    for (unsigned row = 1; row < 6; ++row) {
        line(27 + row * 18, controls[page][row] ? ui_tr(controls[page][row]) : "", UI_TEXT);
    }
    char position[10];
    snprintf(position, sizeof(position), "%u/%u", page + 1, CONTROL_PAGES);
    ui_line(192, 4, 40, position, UI_MUTED, UI_BG);
}

static void draw_system_info(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    uint32_t physical = 0;
    uint32_t configured = 0;
    esp_flash_get_physical_size(NULL, &physical);
    esp_flash_get_size(NULL, &configured);
    const esp_partition_t *app = esp_ota_get_running_partition();
    esp_image_metadata_t image = {0};
    if (app) {
        const esp_partition_pos_t position = {.offset = app->address, .size = app->size};
        esp_image_get_metadata(&position, &image);
    }

    unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    unsigned free_heap = (unsigned)heap_caps_get_free_size(caps);
    unsigned minimum = (unsigned)heap_caps_get_minimum_free_size(caps);
    unsigned largest = (unsigned)heap_caps_get_largest_free_block(caps);
    size_t total = 0;
    size_t free_bytes = 0;
    esp_err_t fs = storage_space(&total, &free_bytes);
    char message[52];
    bool ko = ui_language() == UI_KOREAN;
    snprintf(message, sizeof(message), ko ? "ESP32 v%u.%u  코어 %u" : "ESP32 rev %u.%u   Cores %u",
             chip.revision / 100, chip.revision % 100, chip.cores);
    line(26, message, UI_TEXT);
    snprintf(message, sizeof(message), ko ? "플래시 %" PRIu32 "/%" PRIu32 " MiB" : "Flash %" PRIu32 "/%" PRIu32 " MiB",
             configured >> 20, physical >> 20);
    line(41, message, UI_TEXT);
    if (fs == ESP_OK) {
        snprintf(message, sizeof(message), ko ? "저장 여유 %u/%u KiB" : "Files free: %u/%u KiB",
                 (unsigned)(free_bytes >> 10), (unsigned)(total >> 10));
        line(56, message, UI_TEXT);
    } else {
        line(56, ui_tr("Files unavailable"), UI_MUTED);
    }
    snprintf(message, sizeof(message), ko ? "펌웨어 %" PRIu32 " B" : "Firmware: %" PRIu32 " B", image.image_len);
    line(71, message, UI_TEXT);
    snprintf(message, sizeof(message), ko ? "여유 RAM %u B" : "Free RAM: %u B", free_heap);
    line(86, message, UI_TEXT);
    snprintf(message, sizeof(message), ko ? "최저 여유 %u B" : "Minimum free RAM: %u B", minimum);
    line(101, message, UI_TEXT);
    snprintf(message, sizeof(message), ko ? "최대 연속 %u B" : "Largest RAM block: %u B", largest);
    line(116, message, UI_TEXT);
    ESP_LOGI(TAG, "SYSTEM app=%s image=%" PRIu32 " flash=%" PRIu32 "/%" PRIu32 " files=%u/%u",
             app ? app->label : "unknown", image.image_len, configured, physical, (unsigned)free_bytes, (unsigned)total);
}

static void render_builtin(void *context, bool new_view)
{
    const shell_t *shell = context;
    static const char *const titles[] = {
        "TinyPC", "Settings", "", "System info", "Controls",
    };
    if (new_view) {
        ui_clear();
        ui_title(shell->view == SETTING_EDIT ? settings_items[shell->setting] : titles[shell->view]);
    }

    switch (shell->view) {
    case HOME:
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
    case CONTROLS:
        draw_controls(shell->controls_page);
        break;
    }
}

static bool select_event(button_event_t event)
{
    return event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD || event == BUTTON_EVENT_LEFT_EXTENDED;
}

static unsigned move_choice(unsigned choice, button_event_t event, unsigned count)
{
    if (count == 0) {
        return choice;
    }
    if (event == BUTTON_EVENT_LEFT_TAP) {
        return (choice + 1) % count;
    }
    if (event == BUTTON_EVENT_RIGHT_TAP) {
        return (choice + count - 1) % count;
    }
    return choice;
}

static app_action_t dispatch_builtin(void *context, button_event_t event)
{
    shell_t *shell = context;
    view_t previous = shell->view;
    shell->notice = NULL;
    bool both = event == BUTTON_EVENT_BOTH_TAP || event == BUTTON_EVENT_BOTH_HOLD;
    switch (shell->view) {
    case HOME:
        return APP_CLOSE;
    case SETTINGS:
        if (both) {
            shell->view = HOME;
        } else if (select_event(event)) {
            if (shell->setting == SHOW_CONTROLS) {
                shell->controls_page = 0;
                shell->view = CONTROLS;
            } else {
                shell->preview = shell->setting == BRIGHTNESS ? shell->brightness :
                                 shell->setting == INPUT_METHOD ? text_input_method() :
                                 shell->setting == LANGUAGE ? ui_language() : shell->timeout_index;
                shell->view = SETTING_EDIT;
            }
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
        } else if (shell->setting == INPUT_METHOD) {
            shell->preview = move_choice(shell->preview, event, INPUT_METHOD_COUNT);
        } else if (shell->setting == LANGUAGE) {
            shell->preview = move_choice(shell->preview, event, UI_LANGUAGE_COUNT);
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
        if (both) {
            shell->view = HOME;
        }
        break;
    case CONTROLS:
        if (both) {
            shell->view = event == BUTTON_EVENT_BOTH_TAP ? SETTINGS : HOME;
        } else {
            shell->controls_page = move_choice(shell->controls_page, event, CONTROL_PAGES);
        }
        break;
    }
    if (shell->view == HOME) {
        return APP_CLOSE;
    }
    return shell->view == previous ? APP_REDRAW : APP_REDRAW_PAGE;
}

static void open_settings(void *context)
{
    shell_t *shell = context;
    shell->view = SETTINGS;
    shell->setting = BRIGHTNESS;
}

static void open_system_info(void *context)
{
    shell_t *shell = context;
    shell->view = SYSTEM_INFO;
}

static const app_t games_menu = {.name = "Games"};

// Register games here so they appear only inside Games.
static const app_t *const games[] = {
#ifdef CONFIG_TINYPC_DOOM
    &doom_app,
#endif
    &(const app_t){.name = "Quickdraw", .open = quickdraw_open, .close = quickdraw_close, .input = quickdraw_input, .draw = quickdraw_draw},
    &(const app_t){.name = "Chess", .open = chess_app_open, .close = chess_app_close, .input = chess_app_input, .draw = chess_app_draw},
};

static const app_t *const apps[] = {
    &(const app_t){.name = "Settings", .open = open_settings, .input = dispatch_builtin, .draw = render_builtin},
    &(const app_t){.name = "System info", .open = open_system_info, .input = dispatch_builtin, .draw = render_builtin},
    &games_menu,
#ifdef CONFIG_TINYPC_NETWORKING
    &wifi_app,
    &web_app,
    &easymsg_app,
    &weather_app,
#endif
};
enum { APP_COUNT = sizeof(apps) / sizeof(apps[0]), GAME_COUNT = sizeof(games) / sizeof(games[0]) };

#ifdef CONFIG_TINYPC_NETWORKING
static unsigned signal_bars(int8_t rssi)
{
    if (rssi >= 0) {
        return 0;
    }
    return 1 + (rssi >= -75) + (rssi >= -67) + (rssi >= -55);
}

static void render_home_status(bool force)
{
    enum { Y = 4, WIFI_X = 86, STATUS_X = 148, CLOCK_X = BOARD_LCD_WIDTH - MARGIN - 60 };
    static char last_clock[6];
    static wifi_status_t last_link;
    static unsigned last_bars;
    static const char *const labels[] = {"off", "--", "..."};
    struct tm local;
    char clock[6] = "--:--";
    if (system_clock_local(&local)) {
        strftime(clock, sizeof(clock), "%H:%M", &local);
    }
    int8_t rssi;
    wifi_status_t link = wifi_service_link_status(&rssi);
    unsigned bars = signal_bars(rssi);
    bool link_changed = force || link != last_link;
    bool signal_changed = link_changed || bars != last_bars;
    bool clock_changed = force || strcmp(clock, last_clock) != 0;
    if (force) {
        ESP_ERROR_CHECK(display_text_scaled(WIFI_X, Y, "Wi-Fi", 2, UI_ACCENT, UI_BG));
    }
    if (signal_changed) {
        if (link == WIFI_STATUS_CONNECTED) {
            if (link_changed) {
                ESP_ERROR_CHECK(display_fill(STATUS_X, Y, CLOCK_X - STATUS_X, 16, UI_BG));
            }
            for (unsigned bar = 0; bar < 4; ++bar) {
                int height = 4 + 4 * bar;
                ESP_ERROR_CHECK(display_fill(STATUS_X + 5 * bar, Y + 16 - height, 4, height,
                                             bar < bars ? UI_ACCENT : UI_PANEL));
            }
        } else {
            const char *label = link == WIFI_STATUS_OFF && ui_language() == UI_KOREAN ? "끔" : labels[link];
            ui_line(STATUS_X, Y, CLOCK_X - STATUS_X, label, UI_ACCENT, UI_BG);
        }
        last_link = link;
        last_bars = bars;
    }
    if (clock_changed) {
        ESP_ERROR_CHECK(display_text_scaled(CLOCK_X, Y, clock, 2, UI_ACCENT, UI_BG));
        memcpy(last_clock, clock, sizeof(last_clock));
    }
#ifdef CONFIG_TINYPC_NETWORK_TESTS
    if (signal_changed || clock_changed) {
        const char *state = link == WIFI_STATUS_CONNECTED ? "OK" : labels[link];
        ESP_LOGI(TAG, "HOME_STATUS Wi-Fi %s  %s bars=%u rssi=%d", state, clock, bars, rssi);
    }
#endif
}
#endif

static void render_home(const shell_t *shell, bool new_page, unsigned previous)
{
    unsigned choice = shell->games_open ? shell->game_choice : shell->home_choice;
    unsigned count = shell->games_open ? GAME_COUNT : APP_COUNT;
    const app_t *const *items = shell->games_open ? games : apps;
    if (new_page) {
        ui_clear();
        ui_title(shell->games_open ? games_menu.name : "TinyPC");
    }
#ifdef CONFIG_TINYPC_NETWORKING
    if (!shell->games_open) {
        render_home_status(new_page);
    }
#endif
    unsigned first = (choice / MENU_ROWS) * MENU_ROWS;
    for (unsigned row = 0; row < MENU_ROWS; ++row) {
        unsigned index = first + row;
        if (new_page || previous / MENU_ROWS != first / MENU_ROWS || index == previous || index == choice) {
            draw_menu_row(row, index < count ? items[index]->name : NULL, index == choice);
        }
    }
}

static void log_view(const shell_t *shell)
{
    unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const char *name = shell->active_app && shell->view == HOME ? shell->active_app->name :
                       shell->games_open ? games_menu.name : view_names[shell->view];
    ESP_LOGI(TAG, "VIEW %s heap=%u minimum=%u largest=%u", name,
             (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps),
             (unsigned)heap_caps_get_largest_free_block(caps));
}

static void route_input(shell_t *shell, button_event_t event)
{
    const app_t *app = shell->active_app;
    if (!app) {
        if (shell->games_open && event == BUTTON_EVENT_BOTH_TAP) {
            shell->games_open = false;
            render_home(shell, true, 0);
            log_view(shell);
            return;
        }
        unsigned *choice = shell->games_open ? &shell->game_choice : &shell->home_choice;
        const app_t *const *items = shell->games_open ? games : apps;
        if (select_event(event)) {
            if (items[*choice] == &games_menu) {
                shell->games_open = true;
                render_home(shell, true, 0);
                log_view(shell);
                return;
            }
            shell->active_app = items[*choice];
            shell->notice = NULL;
            shell->active_app->open(shell);
            shell->active_app->draw(shell, true);
            log_view(shell);
        } else {
            unsigned previous = *choice;
            *choice = move_choice(*choice, event, shell->games_open ? GAME_COUNT : APP_COUNT);
            if (*choice != previous) {
                render_home(shell, false, previous);
                ESP_LOGI(TAG, "%s_SELECTION %s", shell->games_open ? "GAMES" : "HOME", items[*choice]->name);
            }
        }
        return;
    }

    app_action_t action = app->input(shell, event);
    if (action == APP_CLOSE) {
        if (app->close) {
            app->close(shell);
        }
        shell->active_app = NULL;
        shell->view = HOME;
        render_home(shell, true, shell->home_choice);
        log_view(shell);
    } else if (action == APP_REDRAW || action == APP_REDRAW_PAGE) {
        app->draw(shell, action == APP_REDRAW_PAGE);
        if (action == APP_REDRAW_PAGE) {
            log_view(shell);
        }
    }
}

#ifdef CONFIG_TINYPC_WEATHER_TEST
#include "weather_test.h"
static void test_weather_regression(shell_t *shell)
{
    weather_test_run();
    shell->home_choice = 2;
    route_input(shell, BUTTON_EVENT_LEFT_HOLD);
    for (unsigned i = 0; i < GAME_COUNT; i++) {
        route_input(shell, BUTTON_EVENT_LEFT_HOLD);
        assert(shell->active_app == games[i]);
        if (games[i] == &doom_app) {
            route_input(shell, BUTTON_EVENT_LEFT_HOLD);
            assert(doom_playing());
            for (int frame = 0; frame < 20; frame++) {
                vTaskDelay(1);
                doom_frame();
            }
            route_input(shell, BUTTON_EVENT_BOTH_TAP);
            assert(!doom_playing());
            route_input(shell, BUTTON_EVENT_LEFT_HOLD);
            assert(doom_playing());
            doom_frame();
            route_input(shell, BUTTON_EVENT_BOTH_TAP);
            route_input(shell, BUTTON_EVENT_LEFT_TAP);
            route_input(shell, BUTTON_EVENT_LEFT_HOLD);
        } else route_input(shell, BUTTON_EVENT_BOTH_TAP);
        assert(shell->games_open && !shell->active_app);
        route_input(shell, BUTTON_EVENT_LEFT_TAP);
    }
    route_input(shell, BUTTON_EVENT_BOTH_TAP);
    shell->home_choice = 0;
    render_home(shell, true, 0);
    ESP_LOGI("wx-test", "GAMES_PASS");
}
#endif

void app_main(void)
{
    shell_t shell = {.view = HOME};
#ifdef CONFIG_TINYPC_NETWORKING
    system_clock_init();
#endif
    if (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_EXT0) {
        ESP_ERROR_CHECK(rtc_gpio_deinit(BOARD_BUTTON_RIGHT));
        ESP_LOGI(TAG, "POWER_WAKE gpio=%u", BOARD_BUTTON_RIGHT);
    }
    load_settings(&shell);
    esp_err_t files = storage_mount();
#ifdef CONFIG_TINYPC_NETWORKING
    if (files == ESP_OK) {
        web_cache_cleanup();
    }
#endif
    if (files != ESP_OK) {
        ESP_LOGW(TAG, "FILES_UNAVAILABLE %s", esp_err_to_name(files));
    }
    ESP_ERROR_CHECK(display_init());
    ESP_ERROR_CHECK(display_set_brightness(shell.brightness));
#ifdef CONFIG_TINYPC_PLATFORM_TESTS
    platform_test_run(shell.brightness);
    quickdraw_rank_test();
#ifdef CONFIG_TINYPC_NETWORK_TESTS
    web_test_display();
    web_test_reading();
    web_catalog_test();
    web_app_test_menu();
    easymsg_test_packets();
    easymsg_app_test_history();
#endif
    chess_app_test();
    assert(shell.home_choice == 0);
    route_input(&shell, BUTTON_EVENT_RIGHT_HOLD);
    assert(shell.view == SETTINGS && shell.active_app);
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    assert(shell.view == CONTROLS && shell.controls_page == 0);
    route_input(&shell, BUTTON_EVENT_RIGHT_TAP);
    assert(shell.controls_page == CONTROL_PAGES - 1);
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    assert(shell.controls_page == 0);
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    assert(shell.view == SETTINGS && shell.setting == SHOW_CONTROLS);
    ESP_LOGI(TAG, "CONTROLS_NAVIGATION_PASS");
    ui_language_t previous_language = ui_language();
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    assert(shell.view == SETTING_EDIT && shell.setting == LANGUAGE);
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    uint8_t persisted_language;
    ESP_ERROR_CHECK(nvs_get_u8(shell.settings, language_key, &persisted_language));
    assert(shell.view == SETTINGS && ui_language() != previous_language && persisted_language == ui_language());
    assert(!strcmp(ui_tr("Settings"), ui_language() == UI_KOREAN ? "설정" : "Settings"));
    shell.preview = previous_language;
    assert(save_setting(&shell));
    ESP_LOGI(TAG, "LANGUAGE_SELECTION_AND_STORAGE_PASS");
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    assert(shell.view == SYSTEM_INFO && shell.active_app);
    route_input(&shell, BUTTON_EVENT_BOTH_HOLD);
    assert(shell.view == HOME && !shell.active_app);
    ESP_LOGI(TAG, "APP_REGISTRY_PASS");
#endif
    ESP_ERROR_CHECK(button_events_start());
#ifdef CONFIG_TINYPC_PLATFORM_TESTS
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    assert(shell.games_open && !shell.active_app);
    for (unsigned game = 0; game < GAME_COUNT; ++game) {
        route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
        assert(shell.active_app == games[game]);
        route_input(&shell, BUTTON_EVENT_BOTH_TAP);
        assert(shell.games_open && !shell.active_app);
        route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    }
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    assert(!shell.games_open && !shell.active_app);
    shell.home_choice = 0;
    ESP_LOGI(TAG, "GAMES_MENU_NAVIGATION_PASS");
#endif
#ifdef CONFIG_TINYPC_NETWORKING
    esp_err_t wifi = wifi_service_start();
    if (wifi != ESP_OK) {
        ESP_LOGW(TAG, "WIFI_SERVICE_UNAVAILABLE %s", esp_err_to_name(wifi));
    }
#endif
#ifdef CONFIG_TINYPC_NETWORK_TESTS
    wifi_test_start();
#endif
    render_home(&shell, true, shell.home_choice);
    log_view(&shell);

    bool screen_asleep = false;
#ifdef CONFIG_TINYPC_WEATHER_TEST
    test_weather_regression(&shell);
#endif
#ifdef CONFIG_TINYPC_DOOM_TEST
    doom_hardware_test();
    render_home(&shell, true, shell.home_choice);
    // Exercise the normal app dispatcher after the final radio restart.
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    assert(shell.active_app == &doom_app);
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    assert(shell.games_open && !shell.active_app);
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    assert(shell.active_app == &web_app);
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    assert(!shell.active_app);
    ESP_LOGI("doom", "TEST_END");
#endif
    bool pressed = false;
    bool wake_press = false;
    bool power_at_press = false;
    bool power_pending = false;
    int64_t last_activity = esp_timer_get_time();
    for (;;) {
        uint16_t seconds = timeout_seconds[shell.timeout_index];
        bool idle_timer = seconds != 0 && !screen_asleep && !pressed;
        int64_t idle_limit = seconds * 1000000LL;
        TickType_t timeout = portMAX_DELAY;
#ifdef CONFIG_TINYPC_DOOM
        bool playing = shell.active_app == &doom_app && doom_playing();
        if (playing) {
            last_activity = esp_timer_get_time();
            idle_timer = false;
            timeout = 1;
        }
#endif
        if (idle_timer) {
            int64_t remaining = idle_limit - (esp_timer_get_time() - last_activity);
            timeout = remaining > 0 ? pdMS_TO_TICKS(remaining / 1000) + 1 : 0;
        }
#ifdef CONFIG_TINYPC_NETWORKING
        if (shell.active_app == &weather_app) {
            if (weather_poll() && !screen_asleep) {
                weather_app.draw(&shell, false);
                log_view(&shell);
            }
            if (timeout > pdMS_TO_TICKS(1000)) timeout = pdMS_TO_TICKS(1000);
        } else if (!screen_asleep && !shell.active_app && !shell.games_open && timeout > pdMS_TO_TICKS(1000)) {
            timeout = pdMS_TO_TICKS(1000);
        }
#endif
        button_event_t event = button_events_wait(timeout);
        if (event == BUTTON_EVENT_NONE) {
#ifdef CONFIG_TINYPC_DOOM
            if (playing) doom_frame();
#endif
            if (idle_timer && esp_timer_get_time() - last_activity >= idle_limit) {
                ESP_ERROR_CHECK(display_set_sleep(true, 0));
                screen_asleep = true;
                ESP_LOGI(TAG, "SCREEN_SLEEP source=idle timeout=%u", seconds);
            }
#ifdef CONFIG_TINYPC_NETWORKING
            else if (!screen_asleep && !shell.active_app && !shell.games_open) {
                render_home_status(false);
            }
#endif
            continue;
        }
#ifdef CONFIG_TINYPC_NETWORKING
        if (event == BUTTON_EVENT_NETWORK_UPDATE) {
            if (!screen_asleep) {
                if (!shell.active_app && !shell.games_open) {
                    render_home_status(false);
                } else if (shell.active_app == &wifi_app) {
                    wifi_app.draw(&shell, false);
                }
            }
            continue;
        }
#endif
        if (event == BUTTON_EVENT_APP_UPDATE) {
#ifdef CONFIG_TINYPC_NETWORKING
            // Weather consumes worker results at the top of the loop, even with the LCD off.
            if (shell.active_app == &weather_app) continue;
#endif
#ifdef CONFIG_TINYPC_NETWORK_TESTS
            if (!shell.active_app && !screen_asleep && web_app_test_take_flow()) {
                shell.active_app = &web_app;
                web_app.open(&shell);
                web_app_test_start_flow();
            }
#endif
            if (shell.active_app && !screen_asleep) {
                shell.active_app->draw(&shell, false);
            }
#ifdef CONFIG_TINYPC_NETWORK_TESTS
            if (shell.active_app == &web_app && !screen_asleep && web_app_test_step_flow()) {
                route_input(&shell, BUTTON_EVENT_BOTH_TAP);
                web_app_test_finish_flow();
            }
#endif
            continue;
        }
        last_activity = esp_timer_get_time();
        if (event == BUTTON_EVENT_PRESS) {
            pressed = true;
            power_at_press = !shell.active_app && !shell.games_open;
            if (screen_asleep) {
                uint8_t brightness = shell.view == SETTING_EDIT && shell.setting == BRIGHTNESS ? shell.preview : shell.brightness;
                ESP_ERROR_CHECK(display_set_sleep(false, brightness));
                screen_asleep = false;
                wake_press = true;
                ESP_LOGI(TAG, "SCREEN_WAKE view=%s", view_names[shell.view]);
                if (shell.active_app && shell.view == HOME) {
                    shell.active_app->draw(&shell, false);
                }
#ifdef CONFIG_TINYPC_NETWORKING
                if (!shell.active_app && !shell.games_open) {
                    render_home_status(false);
                }
#endif
            } else if (shell.active_app && shell.active_app->button_lifecycle) {
                route_input(&shell, event);
            }
            continue;
        }
        if (event == BUTTON_EVENT_RELEASE) {
            pressed = false;
            wake_press = false;
            if (shell.active_app && shell.active_app->button_lifecycle) {
                route_input(&shell, event);
            }
            if (power_pending) {
#ifdef CONFIG_TINYPC_NETWORKING
                wifi_service_prepare_sleep();
#endif
                ESP_ERROR_CHECK(esp_sleep_enable_ext0_wakeup(BOARD_BUTTON_RIGHT, 0));
                ESP_ERROR_CHECK(display_hold_backlight_off());
                ESP_LOGI(TAG, "POWER_OFF deep sleep, wake GPIO%u", BOARD_BUTTON_RIGHT);
                esp_deep_sleep_start();
            }
            continue;
        }
        if (wake_press) {
            continue;
        }

        if (!(shell.active_app && shell.active_app->private_input)) {
            ESP_LOGI(TAG, "INPUT %s", event_names[event]);
        }
        if (!shell.active_app && !shell.games_open && event == BUTTON_EVENT_BOTH_TAP) {
            ESP_ERROR_CHECK(display_set_sleep(true, 0));
            screen_asleep = true;
            ESP_LOGI(TAG, "SCREEN_SLEEP source=buttons");
            continue;
        }
        if (event == BUTTON_EVENT_BOTH_EXTENDED) {
            if (power_at_press && !shell.active_app) {
                ESP_ERROR_CHECK(display_set_sleep(true, 0));
                screen_asleep = true;
                power_pending = true;
                ESP_LOGI(TAG, "POWER_OFF_REQUEST waiting for GPIO35 release");
            }
            continue;
        }
        if (event == BUTTON_EVENT_LEFT_EXTENDED && !(shell.active_app && shell.active_app->button_lifecycle)) {
            continue;
        }

        route_input(&shell, event);
    }
}
