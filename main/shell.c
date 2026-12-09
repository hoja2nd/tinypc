#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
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

enum {
    BG = 0x1083, PANEL = 0x2126, SELECTED = 0x1acc, TEXT = 0xffff, MUTED = 0xb5f7,
    ACCENT = 0x6ef5, MARGIN = 8, BODY_WIDTH = BOARD_LCD_WIDTH - 2 * MARGIN,
    DEFAULT_BRIGHTNESS = 100, MIN_BRIGHTNESS = 10, BRIGHTNESS_STEP = 10,
};

typedef enum { HOME, EDITOR, EDITOR_MENU, URL_LIST, HISTORY_LIST, SUBMITTED, SETTINGS, SETTING_EDIT, SYSTEM_INFO } view_t;
typedef enum { BRIGHTNESS, SCREEN_TIMEOUT, SETTINGS_COUNT } setting_t;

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
    bool masked;
    bool can_finish_on_hold;
    uint8_t pending_delete_size;
    char pending_delete[4];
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
#endif
static const char *const view_names[] = {
    "HOME", "EDITOR", "EDITOR_MENU", "URL_LIST", "HISTORY_LIST", "SUBMITTED", "SETTINGS", "SETTING_EDIT", "SYSTEM_INFO",
};
static const char *const event_names[] = {
    "none", "left_tap", "right_tap", "both_tap", "left_hold", "right_hold", "both_hold",
    "left_extended", "both_extended", "press", "release", "app_update",
};
enum { SUBMIT, KEEP_EDITING, CANCEL_INPUT, URL_SUGGESTIONS, RECENT_INPUT, PASSWORD_MODE, EDITOR_ITEM_COUNT };
static const char *const editor_items[] = {
    "Submit", "Keep editing", "Cancel input", "URL suggestions", "Recent input", "Password mode",
};
static const char *const settings_items[] = {"Brightness", "Screen timeout"};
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

enum { MENU_ROWS = 3 };

static void draw_menu_row(unsigned row, const char *title, bool selected)
{
    int y = 30 + row * 24;
    uint16_t background = title ? (selected ? SELECTED : PANEL) : BG;
    ESP_ERROR_CHECK(display_fill(MARGIN, y, BODY_WIDTH, 21, background));
    if (title) {
        ESP_ERROR_CHECK(display_utf8_line(MARGIN + 7, y + 2, BODY_WIDTH - 14, &title, TEXT, background));
    }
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
    const text_editor_t *editor = &shell->editor;
    const char *mode = editor->symbols ? "123 and symbols" : (editor->uppercase ? "Uppercase" : "Lowercase");
    clear_body(31, 8);
    line(31, shell->masked ? "Password mode" : mode, ACCENT);
    char current[37];
    text_editor_preview(editor, shell->masked, current, sizeof(current) - 1);
    size_t length = strlen(current);
    current[length] = '_';
    current[length + 1] = '\0';
    const char *cursor = current;
    ESP_ERROR_CHECK(display_utf8_line(MARGIN, 41, BODY_WIDTH, &cursor, TEXT, BG));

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

enum { RESULT_LINES = 5 };

static const char *result_begin(const shell_t *shell, unsigned page)
{
    const char *text = shell->editor.text;
    for (unsigned index = 0; *text && index < page * RESULT_LINES; ++index) {
        text = display_utf8_next_line(text, BODY_WIDTH);
    }
    return text;
}

static void draw_submitted(const shell_t *shell)
{
    if (shell->masked) {
        line(40, "Password accepted", TEXT);
        line(121, "Both: home", MUTED);
        return;
    }
    if (shell->editor.length == 0) {
        line(40, "Empty text", MUTED);
        line(121, "Both: home", MUTED);
        return;
    }
    const char *cursor = result_begin(shell, shell->result_page);
    for (int row = 0; row < RESULT_LINES; ++row) {
        ESP_ERROR_CHECK(display_utf8_line(MARGIN, 29 + row * 17, BODY_WIDTH, &cursor, TEXT, BG));
    }
    clear_body(121, 8);
    line(121, *cursor || shell->result_page ? "L: next   R: previous   Both: home" : "Both: home", MUTED);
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
    line(31, message, TEXT);
    snprintf(message, sizeof(message), "Flash usable/physical: %" PRIu32 "/%" PRIu32 " MiB", configured >> 20, physical >> 20);
    line(43, message, TEXT);
    if (fs == ESP_OK) {
        snprintf(message, sizeof(message), "Files free: %u/%u KiB", (unsigned)(free_bytes >> 10), (unsigned)(total >> 10));
        line(55, message, TEXT);
    } else {
        line(55, "Files: unavailable", MUTED);
    }
    snprintf(message, sizeof(message), "Firmware: %" PRIu32 " B", image.image_len);
    line(67, message, TEXT);
    snprintf(message, sizeof(message), "Free RAM: %u B", free_heap);
    line(79, message, TEXT);
    snprintf(message, sizeof(message), "Minimum free RAM: %u B", minimum);
    line(91, message, TEXT);
    snprintf(message, sizeof(message), "Largest RAM block: %u B", largest);
    line(103, message, TEXT);
    line(121, "Both: back", MUTED);
    ESP_LOGI(TAG, "SYSTEM app=%s image=%" PRIu32 " flash=%" PRIu32 "/%" PRIu32 " files=%u/%u",
             app ? app->label : "unknown", image.image_len, configured, physical, (unsigned)free_bytes, (unsigned)total);
}

static void render_builtin(void *context, bool new_view)
{
    const shell_t *shell = context;
    static const char *const titles[] = {
        "TinyPC", "Text input", "Finish input", "URL suggestions", "Recent input", "Submitted", "Settings", "", "System info",
    };
    if (new_view) {
        ESP_ERROR_CHECK(display_fill(0, 25, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT - 25, BG));
        header(shell->view == SETTING_EDIT ? settings_items[shell->setting] : titles[shell->view]);
    }

    switch (shell->view) {
    case HOME:
        break;
    case EDITOR:
        draw_editor(shell);
        break;
    case EDITOR_MENU:
        draw_list(editor_items, shell->masked ? URL_SUGGESTIONS : EDITOR_ITEM_COUNT, shell->editor_choice);
        line(121, "L: down   R: up   Hold: select", MUTED);
        break;
    case URL_LIST:
    case HISTORY_LIST: {
        const char *items[INPUT_HISTORY_COUNT];
        unsigned count = shell->view == URL_LIST ? shell->suggestion_count : input_history_size(&input_options.history);
        if (count == 0) {
            line(40, shell->view == URL_LIST ? "No suggestions for this text" : "No recent submissions", MUTED);
        }
        for (unsigned item = 0; item < count; ++item) {
            items[item] = shell->view == URL_LIST ? input_options.suggestions[item] : input_options.history.entries[item];
        }
        if (count) {
            draw_list(items, count, shell->list_choice);
        }
        line(121, "L/R: move   Hold: use   Both: back", MUTED);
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

static void use_editor(shell_t *shell, button_event_t event)
{
    bool accepted = true;
    switch (event) {
    case BUTTON_EVENT_LEFT_TAP:
    case BUTTON_EVENT_RIGHT_TAP:
        accepted = text_editor_pick(&shell->editor, event == BUTTON_EVENT_RIGHT_TAP);
        break;
    case BUTTON_EVENT_LEFT_EXTENDED:
        if (shell->can_finish_on_hold) {
            // A 350 ms delete is provisional until this same press is released.
            memcpy(shell->editor.text + shell->editor.length, shell->pending_delete, shell->pending_delete_size);
            shell->editor.length += shell->pending_delete_size;
            shell->editor.text[shell->editor.length] = '\0';
            shell->pending_delete_size = 0;
            shell->editor_choice = 0;
            shell->view = EDITOR_MENU;
        }
        break;
    case BUTTON_EVENT_LEFT_HOLD: {
        uint16_t before = shell->editor.length;
        char tail[sizeof(shell->pending_delete)];
        size_t size = before < sizeof(tail) ? before : sizeof(tail);
        memcpy(tail, shell->editor.text + before - size, size);
        text_editor_undo(&shell->editor);
        if (shell->can_finish_on_hold) {
            size_t removed = before - shell->editor.length;
            shell->pending_delete_size = removed;
            memcpy(shell->pending_delete, tail + size - removed, removed);
        }
        break;
    }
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
    case BUTTON_EVENT_RELEASE:
    case BUTTON_EVENT_APP_UPDATE:
    case BUTTON_EVENT_NONE:
        break;
    }
    if (!accepted) {
        shell->notice = "Text is full";
    }
    if (!shell->masked) {
        ESP_LOGI(TAG, "EDITOR mode=%s length=%u candidates=%u", shell->editor.symbols ? "symbols" :
                 (shell->editor.uppercase ? "upper" : "lower"), shell->editor.length, shell->editor.count);
    }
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
        use_editor(shell, event);
        break;
    case EDITOR_MENU:
        shell->editor_choice = move_choice(shell->editor_choice, event, shell->masked ? URL_SUGGESTIONS : EDITOR_ITEM_COUNT);
        if (event == BUTTON_EVENT_BOTH_TAP) {
            shell->view = EDITOR;
        } else if (event == BUTTON_EVENT_BOTH_HOLD) {
            shell->view = HOME;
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
    shell->masked = false;
    text_editor_start(&shell->editor);
}

static void close_editor(void *context)
{
    shell_t *shell = context;
    text_editor_start(&shell->editor);
    shell->masked = false;
    shell->pending_delete_size = 0;
    memset(shell->pending_delete, 0, sizeof(shell->pending_delete));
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
static const app_t apps[] = {
    {.name = "Text input", .open = open_editor, .close = close_editor, .input = dispatch_builtin, .draw = render_builtin},
    {.name = "Settings", .open = open_settings, .input = dispatch_builtin, .draw = render_builtin},
    {.name = "System info", .open = open_system_info, .input = dispatch_builtin, .draw = render_builtin},
    {.name = "Quickdraw", .open = quickdraw_open, .close = quickdraw_close, .input = quickdraw_input, .draw = quickdraw_draw},
    {.name = "Chess", .open = chess_app_open, .close = chess_app_close, .input = chess_app_input, .draw = chess_app_draw},
};
enum { APP_COUNT = sizeof(apps) / sizeof(apps[0]) };

static void render_home(const shell_t *shell, bool new_page)
{
    if (new_page) {
        ESP_ERROR_CHECK(display_fill(0, 25, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT - 25, BG));
        header("TinyPC");
        line(103, "L: down   R: up   Hold: open", MUTED);
        line(113, "Both tap: screen off", MUTED);
        line(123, "Both hold 1.4s: power off", MUTED);
    }
    unsigned first = (shell->home_choice / MENU_ROWS) * MENU_ROWS;
    for (unsigned row = 0; row < MENU_ROWS; ++row) {
        unsigned index = first + row;
        draw_menu_row(row, index < APP_COUNT ? apps[index].name : NULL, index == shell->home_choice);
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
            shell->active_app = &apps[shell->home_choice];
            shell->notice = NULL;
            shell->active_app->open(shell);
            shell->active_app->draw(shell, true);
            log_view(shell);
        } else {
            unsigned previous = shell->home_choice;
            shell->home_choice = move_choice(shell->home_choice, event, APP_COUNT);
            if (shell->home_choice != previous) {
                render_home(shell, false);
                ESP_LOGI(TAG, "HOME_SELECTION %s", apps[shell->home_choice].name);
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
        render_home(shell, true);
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
    chess_app_test();
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    assert(shell.home_choice == 1);
    route_input(&shell, BUTTON_EVENT_RIGHT_HOLD);
    assert(shell.view == SETTINGS && shell.active_app);
    route_input(&shell, BUTTON_EVENT_BOTH_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_TAP);
    route_input(&shell, BUTTON_EVENT_LEFT_HOLD);
    assert(shell.view == SYSTEM_INFO && shell.active_app);
    route_input(&shell, BUTTON_EVENT_BOTH_HOLD);
    assert(shell.view == HOME && !shell.active_app);
    shell.home_choice = 0;
    ESP_LOGI(TAG, "APP_REGISTRY_PASS");
#endif
    ESP_ERROR_CHECK(button_events_start());
    render_home(&shell, true);
    log_view(&shell);

    bool screen_asleep = false;
    bool pressed = false;
    bool wake_press = false;
    bool power_at_press = false;
    bool power_pending = false;
    int64_t last_activity = esp_timer_get_time();
    for (;;) {
        uint16_t seconds = timeout_seconds[shell.timeout_index];
        TickType_t timeout = portMAX_DELAY;
        if (seconds != 0 && !screen_asleep && !pressed) {
            int64_t remaining = (int64_t)seconds * 1000000 - (esp_timer_get_time() - last_activity);
            timeout = remaining > 0 ? pdMS_TO_TICKS((remaining + 999) / 1000) : 0;
        }
        button_event_t event = button_events_wait(timeout);
        if (event == BUTTON_EVENT_NONE) {
            ESP_ERROR_CHECK(display_set_sleep(true, 0));
            screen_asleep = true;
            ESP_LOGI(TAG, "SCREEN_SLEEP source=idle timeout=%u", seconds);
            continue;
        }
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
            shell.can_finish_on_hold = shell.view == EDITOR && text_editor_is_root(&shell.editor);
            shell.pending_delete_size = 0;
            if (screen_asleep) {
                uint8_t brightness = shell.view == SETTING_EDIT && shell.setting == BRIGHTNESS ? shell.preview : shell.brightness;
                ESP_ERROR_CHECK(display_set_sleep(false, brightness));
                screen_asleep = false;
                wake_press = true;
                ESP_LOGI(TAG, "SCREEN_WAKE view=%s", view_names[shell.view]);
                if (shell.active_app && shell.view == HOME) {
                    shell.active_app->draw(&shell, false);
                }
            }
            continue;
        }
        if (event == BUTTON_EVENT_RELEASE) {
            pressed = false;
            wake_press = false;
            shell.can_finish_on_hold = false;
            shell.pending_delete_size = 0;
            memset(shell.pending_delete, 0, sizeof(shell.pending_delete));
            if (power_pending) {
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

        if (!shell.masked) {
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
        if (event == BUTTON_EVENT_LEFT_EXTENDED && (!shell.can_finish_on_hold || shell.view != EDITOR)) {
            continue;
        }

        route_input(&shell, event);
    }
}
