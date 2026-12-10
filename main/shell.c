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
#include "input_history.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "quickdraw.h"
#include "storage.h"
#include "text_editor.h"
#include "ui.h"
#ifdef CONFIG_TINYPC_NETWORKING
#include "easymsg_app.h"
#include "system_clock.h"
#include "web_app.h"
#include "wifi_app.h"
#include "wifi_service.h"
#endif

enum {
    MARGIN = UI_MARGIN, BODY_WIDTH = BOARD_LCD_WIDTH - 2 * MARGIN,
    DEFAULT_BRIGHTNESS = 100, MIN_BRIGHTNESS = 10, BRIGHTNESS_STEP = 10,
};

typedef enum { HOME, EDITOR, EDITOR_MENU, URL_LIST, HISTORY_LIST, SUBMITTED, SETTINGS, SETTING_EDIT, SYSTEM_INFO, CONTROLS } view_t;
typedef enum { BRIGHTNESS, SCREEN_TIMEOUT, SHOW_CONTROLS, SETTINGS_COUNT } setting_t;

static const uint16_t timeout_seconds[] = {0, 15, 30, 60, 120, 300};
enum { TIMEOUT_COUNT = sizeof(timeout_seconds) / sizeof(timeout_seconds[0]) };

typedef struct {
    view_t view;
    const app_t *active_app;
    unsigned home_choice;
    unsigned editor_choice;
    unsigned list_choice;
    unsigned result_page;
    unsigned suggestion_count;
    unsigned controls_page;
    bool masked;
    bool keep_draft;
    bool draft_masked;
    view_t editor_parent;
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
#endif
static const char *const view_names[] = {
    "HOME", "EDITOR", "EDITOR_MENU", "URL_LIST", "HISTORY_LIST", "SUBMITTED", "SETTINGS", "SETTING_EDIT", "SYSTEM_INFO", "CONTROLS",
};
static const char *const event_names[] = {
    "none", "left_tap", "right_tap", "both_tap", "left_hold", "right_hold", "both_hold",
    "left_extended", "both_extended", "press", "release", "app_update", "network_update",
};
enum { SUBMIT, KEEP_EDITING, CANCEL_INPUT, URL_SUGGESTIONS, RECENT_INPUT, PASSWORD_MODE, EDITOR_ITEM_COUNT };
static const char *const editor_items[] = {
    "Submit", "Keep editing", "Cancel input", "URL suggestions", "Recent input", "Password mode",
};
static const char *const settings_items[] = {"Brightness", "Screen timeout", "Controls"};
static union {
    input_history_t history;
    char suggestions[URL_SUGGESTION_COUNT][TEXT_EDITOR_LIMIT + 1];
} input_options;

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
    ESP_ERROR_CHECK(display_fill(MARGIN, y, BODY_WIDTH, height, UI_BG));
}

static void line(int y, const char *message, uint16_t ink)
{
    ui_line(MARGIN, y, BODY_WIDTH, message, ink, UI_BG);
}

enum { MENU_ROWS = 5 };

static void draw_menu_row(unsigned row, const char *title, bool selected)
{
    ui_row(MARGIN, 27 + row * 21, BODY_WIDTH, 20, title, title && selected);
}

static void draw_list(const char *const *items, unsigned count, unsigned selected)
{
    unsigned first = selected / MENU_ROWS * MENU_ROWS;
    for (unsigned row = 0; row < MENU_ROWS; ++row) {
        unsigned index = first + row;
        draw_menu_row(row, index < count ? items[index] : NULL, index == selected);
    }
}

static void draw_editor(const shell_t *shell)
{
    text_editor_draw(&shell->editor, shell->masked, shell->notice);
}

enum { RESULT_LINES = 6 };

static const char *result_begin(const shell_t *shell, unsigned page)
{
    const char *text = shell->editor.text;
    for (unsigned index = 0; *text && index < page * RESULT_LINES; ++index) {
        text = display_ui_next_line(text, BODY_WIDTH);
    }
    return text;
}

static void draw_submitted(const shell_t *shell)
{
    if (shell->masked) {
        line(40, "Password accepted", UI_TEXT);
        return;
    }
    if (shell->editor.length == 0) {
        line(40, "Empty text", UI_MUTED);
        return;
    }
    const char *cursor = result_begin(shell, shell->result_page);
    for (int row = 0; row < RESULT_LINES; ++row) {
        ESP_ERROR_CHECK(display_ui_line(MARGIN, 28 + row * 17, BODY_WIDTH, &cursor, UI_TEXT, UI_BG));
    }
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
        int y = 27 + row * 25;
        uint16_t background = row == shell->setting ? UI_SELECTED : UI_BG;
        char value[12];
        ui_row(MARGIN, y, BODY_WIDTH, 24, settings_items[row], row == shell->setting);
        if (row != SHOW_CONTROLS) {
            setting_value(value, row, row == BRIGHTNESS ? shell->brightness : shell->timeout_index);
            ui_line(170, y + 4, 62, value, UI_ACCENT, background);
        }
    }
    line(110, shell->notice ? shell->notice : "", UI_ACCENT);
}

static void draw_setting_edit(const shell_t *shell)
{
    char value[12];
    setting_value(value, shell->setting, shell->preview);
    clear_body(45, 80);
    ESP_ERROR_CHECK(display_text_scaled(MARGIN, 48, value, 2, UI_ACCENT, UI_BG));
    if (shell->setting == BRIGHTNESS) {
        ESP_ERROR_CHECK(display_fill(MARGIN, 87, BODY_WIDTH, 7, UI_PANEL));
        ESP_ERROR_CHECK(display_fill(MARGIN, 87, shell->preview * BODY_WIDTH / 100, 7, UI_ACCENT));
    }
    if (shell->notice) {
        line(108, shell->notice, UI_ACCENT);
    }
}

static const char *const controls[][6] = {
    {"Navigation", "Tap left  Down / next", "Tap right  Up / previous", "Hold either  Open / select", "Tap both  Back", NULL},
    {"Home and power", "Tap both  Screen off", "Any button  Screen on", "Hold both 1.4 s  Power off", "Release both for deep sleep", "Right button  Wake"},
    {"Text input", "Tap left/right  Pick group", "Hold left  Undo / delete", "Hold right  Space", "Tap both  Back; keeps draft", "Hold both  Input modes"},
    {"Finish text", "Start at the full group", "Hold left 1.4 s  Finish", "Release early  Delete", "Hold either to select a mode", NULL},
    {"Settings", "Tap left/right  Adjust", "Hold either  Save", "Tap both  Cancel edit", "Hold both  Return home", NULL},
    {"Chess", "Tap left/right  Move focus", "Hold either  Confirm", "Tap both  Back one step", "Hold both  Leave chess", NULL},
    {"Quickdraw", "Tap left/right  Change tab", "Hold either  Start duel", "Left button  Fire", "Both buttons  Back", NULL},
    {"Web", "Search  Address or words", "Hold left 1.4 s  Finish", "Hold either  Page actions", "Tap left/right  Turn page", "Tap both  Back"},
    {"EasyMsg", "Tap left in chat  Type", "Tap right  Older message", "Hold right  Newer message", "Hold both in chat  Retry", "Tap both  Back"},
};
enum { CONTROL_PAGES = sizeof(controls) / sizeof(controls[0]) };

static void draw_controls(unsigned page)
{
    line(27, controls[page][0], UI_ACCENT);
    for (unsigned row = 1; row < 6; ++row) {
        line(27 + row * 18, controls[page][row] ? controls[page][row] : "", UI_TEXT);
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
    char message[38];
    snprintf(message, sizeof(message), "ESP32 rev %u.%u   Cores %u", chip.revision / 100, chip.revision % 100, chip.cores);
    line(26, message, UI_TEXT);
    snprintf(message, sizeof(message), "Flash %" PRIu32 "/%" PRIu32 " MiB", configured >> 20, physical >> 20);
    line(41, message, UI_TEXT);
    if (fs == ESP_OK) {
        snprintf(message, sizeof(message), "Files free: %u/%u KiB", (unsigned)(free_bytes >> 10), (unsigned)(total >> 10));
        line(56, message, UI_TEXT);
    } else {
        line(56, "Files unavailable", UI_MUTED);
    }
    snprintf(message, sizeof(message), "Firmware: %" PRIu32 " B", image.image_len);
    line(71, message, UI_TEXT);
    snprintf(message, sizeof(message), "Free RAM: %u B", free_heap);
    line(86, message, UI_TEXT);
    snprintf(message, sizeof(message), "Minimum free RAM: %u B", minimum);
    line(101, message, UI_TEXT);
    snprintf(message, sizeof(message), "Largest RAM block: %u B", largest);
    line(116, message, UI_TEXT);
    ESP_LOGI(TAG, "SYSTEM app=%s image=%" PRIu32 " flash=%" PRIu32 "/%" PRIu32 " files=%u/%u",
             app ? app->label : "unknown", image.image_len, configured, physical, (unsigned)free_bytes, (unsigned)total);
}

static void render_builtin(void *context, bool new_view)
{
    const shell_t *shell = context;
    static const char *const titles[] = {
        "TinyPC", "Text input", "Finish input", "URL suggestions", "Recent input", "Submitted", "Settings", "", "System info", "Controls",
    };
    if (new_view) {
        ui_clear();
        ui_title(shell->view == SETTING_EDIT ? settings_items[shell->setting] : titles[shell->view]);
    }

    switch (shell->view) {
    case HOME:
        break;
    case EDITOR:
        draw_editor(shell);
        break;
    case EDITOR_MENU:
        draw_list(editor_items, shell->masked ? URL_SUGGESTIONS : EDITOR_ITEM_COUNT, shell->editor_choice);
        break;
    case URL_LIST:
    case HISTORY_LIST: {
        const char *items[INPUT_HISTORY_COUNT];
        unsigned count = shell->view == URL_LIST ? shell->suggestion_count : input_history_size(&input_options.history);
        if (count == 0) {
            line(40, shell->view == URL_LIST ? "No URL suggestions" : "No recent submissions", UI_MUTED);
        }
        for (unsigned item = 0; item < count; ++item) {
            items[item] = shell->view == URL_LIST ? input_options.suggestions[item] : input_options.history.entries[item];
        }
        if (count) {
            draw_list(items, count, shell->list_choice);
        }
        break;
    }
    case SUBMITTED:
        draw_submitted(shell);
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

static app_action_t use_editor(shell_t *shell, button_event_t event)
{
    text_input_action_t action = text_editor_handle(&shell->editor, event);
    if (action == TEXT_INPUT_KEEP) {
        return APP_KEEP;
    }
    if (action == TEXT_INPUT_FULL) {
        shell->notice = "Text is full";
    }
    if (action == TEXT_INPUT_BACK) {
        shell->view = shell->editor_parent;
        shell->keep_draft = shell->view == HOME;
        return shell->keep_draft ? APP_CLOSE : APP_REDRAW_PAGE;
    }
    if (!shell->masked) {
        static const char *const modes[] = {"lower", "upper", "symbols"};
        ESP_LOGI(TAG, "EDITOR mode=%s length=%u candidates=%u menu=%d", modes[shell->editor.mode],
                 shell->editor.length, shell->editor.count, shell->editor.mode_menu);
    }
    if (action == TEXT_INPUT_FINISH) {
        shell->editor_choice = 0;
        shell->view = EDITOR_MENU;
        return APP_REDRAW_PAGE;
    }
    return APP_REDRAW;
}

static void editor_menu_select(shell_t *shell)
{
    switch (shell->editor_choice) {
    case SUBMIT:
        shell->view = SUBMITTED;
        shell->result_page = 0;
        if (!shell->masked) {
            esp_err_t load = input_history_load(&input_options.history);
            esp_err_t save = load == ESP_OK || load == ESP_ERR_NOT_FOUND ?
                input_history_record(&input_options.history, shell->editor.text) : load;
            ESP_LOGI(TAG, "TEXT_SUBMITTED length=%u history=%s", shell->editor.length, esp_err_to_name(save));
        }
        break;
    case KEEP_EDITING:
        shell->view = EDITOR;
        shell->editor_parent = EDITOR_MENU;
        break;
    case CANCEL_INPUT:
        shell->view = HOME;
        break;
    case URL_SUGGESTIONS:
        shell->suggestion_count = input_url_suggestions(shell->editor.text, input_options.suggestions);
        shell->list_choice = 0;
        shell->view = URL_LIST;
        break;
    case RECENT_INPUT:
        input_history_load(&input_options.history);
        shell->list_choice = 0;
        shell->view = HISTORY_LIST;
        break;
    case PASSWORD_MODE:
        shell->masked = true;
        shell->view = EDITOR;
        shell->editor_parent = EDITOR_MENU;
        break;
    }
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
    case EDITOR:
        return use_editor(shell, event);
    case EDITOR_MENU:
        shell->editor_choice = move_choice(shell->editor_choice, event, shell->masked ? URL_SUGGESTIONS : EDITOR_ITEM_COUNT);
        if (event == BUTTON_EVENT_BOTH_TAP) {
            shell->view = EDITOR;
            shell->editor_parent = EDITOR_MENU;
        } else if (event == BUTTON_EVENT_BOTH_HOLD) {
            shell->view = HOME;
            shell->keep_draft = true;
        } else if (select_event(event)) {
            editor_menu_select(shell);
        }
        break;
    case URL_LIST:
    case HISTORY_LIST: {
        unsigned count = shell->view == URL_LIST ? shell->suggestion_count : input_history_size(&input_options.history);
        if (both) {
            shell->view = event == BUTTON_EVENT_BOTH_TAP ? EDITOR_MENU : HOME;
        } else if (select_event(event) && count) {
            const char *choice = shell->view == URL_LIST ? input_options.suggestions[shell->list_choice] :
                input_options.history.entries[shell->list_choice];
            if (text_editor_set(&shell->editor, choice)) {
                shell->editor_parent = shell->view;
                shell->view = EDITOR;
            }
        } else {
            shell->list_choice = move_choice(shell->list_choice, event, count);
        }
        break;
    }
    case SETTINGS:
        if (both) {
            shell->view = HOME;
        } else if (select_event(event)) {
            if (shell->setting == SHOW_CONTROLS) {
                shell->controls_page = 0;
                shell->view = CONTROLS;
            } else {
                shell->preview = shell->setting == BRIGHTNESS ? shell->brightness : shell->timeout_index;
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
    case SUBMITTED:
        if (!shell->masked && event == BUTTON_EVENT_LEFT_TAP && *result_begin(shell, shell->result_page + 1)) {
            ++shell->result_page;
        } else if (event == BUTTON_EVENT_RIGHT_TAP && shell->result_page > 0) {
            --shell->result_page;
        }
        if (both) {
            shell->view = HOME;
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

static void open_editor(void *context)
{
    shell_t *shell = context;
    shell->view = EDITOR;
    shell->editor_parent = HOME;
    shell->masked = shell->keep_draft && shell->draft_masked;
    if (!shell->keep_draft) {
        text_editor_start(&shell->editor);
    }
    shell->keep_draft = false;
}

static void close_editor(void *context)
{
    shell_t *shell = context;
    shell->draft_masked = shell->keep_draft && shell->masked;
    if (!shell->keep_draft) {
        text_editor_start(&shell->editor);
    }
    shell->masked = false;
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

// Register another app by adding its descriptor here. The shell owns one active app.
static const app_t *const apps[] = {
    &(const app_t){.name = "Text input", .open = open_editor, .close = close_editor, .input = dispatch_builtin, .draw = render_builtin},
    &(const app_t){.name = "Settings", .open = open_settings, .input = dispatch_builtin, .draw = render_builtin},
    &(const app_t){.name = "System info", .open = open_system_info, .input = dispatch_builtin, .draw = render_builtin},
    &(const app_t){.name = "Quickdraw", .open = quickdraw_open, .close = quickdraw_close, .input = quickdraw_input, .draw = quickdraw_draw},
    &(const app_t){.name = "Chess", .open = chess_app_open, .close = chess_app_close, .input = chess_app_input, .draw = chess_app_draw},
#ifdef CONFIG_TINYPC_NETWORKING
    &wifi_app,
    &web_app,
    &easymsg_app,
#endif
};
enum { APP_COUNT = sizeof(apps) / sizeof(apps[0]) };

#ifdef CONFIG_TINYPC_NETWORKING
static void render_home_status(bool force)
{
    enum { X = 104 };
    static char last[19];
    static const char *const wifi[] = {"Wi-Fi off", "Wi-Fi --", "Wi-Fi ...", "Wi-Fi OK"};
    struct tm local;
    char clock[6] = "--:--";
    if (system_clock_local(&local)) {
        strftime(clock, sizeof(clock), "%H:%M", &local);
    }
    char status[sizeof(last)];
    snprintf(status, sizeof(status), "%s  %s", wifi[wifi_service_status()], clock);
    if (!force && strcmp(status, last) == 0) {
        return;
    }
    strcpy(last, status);
    ui_line(X, 4, BOARD_LCD_WIDTH - X - MARGIN, status, UI_ACCENT, UI_BG);
#ifdef CONFIG_TINYPC_NETWORK_TESTS
    ESP_LOGI(TAG, "HOME_STATUS %s", status);
#endif
}
#endif

static void render_home(const shell_t *shell, bool new_page, unsigned previous)
{
    if (new_page) {
        ui_clear();
        ui_title("TinyPC");
    }
#ifdef CONFIG_TINYPC_NETWORKING
    render_home_status(new_page);
#endif
    unsigned first = (shell->home_choice / MENU_ROWS) * MENU_ROWS;
    for (unsigned row = 0; row < MENU_ROWS; ++row) {
        unsigned index = first + row;
        if (new_page || previous / MENU_ROWS != first / MENU_ROWS || index == previous || index == shell->home_choice) {
            draw_menu_row(row, index < APP_COUNT ? apps[index]->name : NULL, index == shell->home_choice);
        }
    }
}

static void log_view(const shell_t *shell)
{
    unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    const char *name = shell->active_app && shell->view == HOME ? shell->active_app->name : view_names[shell->view];
    ESP_LOGI(TAG, "VIEW %s heap=%u minimum=%u largest=%u", name,
             (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps),
             (unsigned)heap_caps_get_largest_free_block(caps));
}

static void route_input(shell_t *shell, button_event_t event)
{
    const app_t *app = shell->active_app;
    if (!app) {
        if (select_event(event)) {
            shell->active_app = apps[shell->home_choice];
            shell->notice = NULL;
            shell->active_app->open(shell);
            shell->active_app->draw(shell, true);
            log_view(shell);
        } else {
            unsigned previous = shell->home_choice;
            shell->home_choice = move_choice(shell->home_choice, event, APP_COUNT);
            if (shell->home_choice != previous) {
                render_home(shell, false, previous);
                ESP_LOGI(TAG, "HOME_SELECTION %s", apps[shell->home_choice]->name);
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
#endif
    chess_app_test();
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    assert(shell.home_choice == 1);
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
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    assert(shell.view == SYSTEM_INFO && shell.active_app);
    route_input(&shell, BUTTON_EVENT_BOTH_HOLD);
    assert(shell.view == HOME && !shell.active_app);
    shell.home_choice = 0;
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    assert(shell.view == EDITOR);
    assert(text_editor_set(&shell.editor, "kept"));
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    assert(shell.view == HOME && shell.keep_draft);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    assert(shell.view == EDITOR && strcmp(shell.editor.text, "kept") == 0);
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    shell.keep_draft = false;
    close_editor(&shell);
    ESP_LOGI(TAG, "EDITOR_HOME_DRAFT_PASS");
    ESP_LOGI(TAG, "APP_REGISTRY_PASS");
#endif
    ESP_ERROR_CHECK(button_events_start());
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
        if (idle_timer) {
            int64_t remaining = idle_limit - (esp_timer_get_time() - last_activity);
            timeout = remaining > 0 ? pdMS_TO_TICKS(remaining / 1000) + 1 : 0;
        }
#ifdef CONFIG_TINYPC_NETWORKING
        if (!screen_asleep && !shell.active_app && timeout > pdMS_TO_TICKS(1000)) {
            timeout = pdMS_TO_TICKS(1000);
        }
#endif
        button_event_t event = button_events_wait(timeout);
        if (event == BUTTON_EVENT_NONE) {
            if (idle_timer && esp_timer_get_time() - last_activity >= idle_limit) {
                ESP_ERROR_CHECK(display_set_sleep(true, 0));
                screen_asleep = true;
                ESP_LOGI(TAG, "SCREEN_SLEEP source=idle timeout=%u", seconds);
            }
#ifdef CONFIG_TINYPC_NETWORKING
            else if (!screen_asleep && !shell.active_app) {
                render_home_status(false);
            }
#endif
            continue;
        }
#ifdef CONFIG_TINYPC_NETWORKING
        if (event == BUTTON_EVENT_NETWORK_UPDATE) {
            if (!screen_asleep) {
                if (!shell.active_app) {
                    render_home_status(false);
                } else if (shell.active_app == &wifi_app) {
                    wifi_app.draw(&shell, false);
                }
            }
            continue;
        }
#endif
        if (event == BUTTON_EVENT_APP_UPDATE) {
            if (shell.active_app && !screen_asleep) {
                shell.active_app->draw(&shell, false);
            }
            continue;
        }
        last_activity = esp_timer_get_time();
        if (event == BUTTON_EVENT_PRESS) {
            pressed = true;
            power_at_press = !shell.active_app;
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
                if (!shell.active_app) {
                    render_home_status(false);
                }
#endif
            } else if (shell.view == EDITOR || (shell.active_app && shell.active_app->button_lifecycle)) {
                route_input(&shell, event);
            }
            continue;
        }
        if (event == BUTTON_EVENT_RELEASE) {
            pressed = false;
            wake_press = false;
            if (shell.view == EDITOR || (shell.active_app && shell.active_app->button_lifecycle)) {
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

        if (!shell.masked && !(shell.active_app && shell.active_app->private_input)) {
            ESP_LOGI(TAG, "INPUT %s", event_names[event]);
        }
        if (!shell.active_app && event == BUTTON_EVENT_BOTH_TAP) {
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
        if (event == BUTTON_EVENT_LEFT_EXTENDED && shell.view != EDITOR && !(shell.active_app && shell.active_app->button_lifecycle)) {
            continue;
        }

        route_input(&shell, event);
    }
}
