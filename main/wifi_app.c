#include "wifi_app.h"

#include <stdio.h>
#include <string.h>
#include "board.h"
#include "display.h"
#include "text_editor.h"
#include "ui.h"
#include "wifi_service.h"

enum { MARGIN = UI_MARGIN, BODY_WIDTH = BOARD_LCD_WIDTH - 2 * MARGIN, NETWORK_ROWS = 3, MENU_COUNT = 4 };
typedef enum { MENU, NEARBY, SAVED, NETWORK, PASSWORD, PASSWORD_CONFIRM, FORGET_CONFIRM, DISCARD_DRAFT } page_t;

static page_t page;
static page_t origin;
static page_t drawn_page;
static unsigned selection;
static wifi_network_t network;
static wifi_network_t password_target;
static wifi_snapshot_t snapshot;
static text_editor_t password;
static const char *notice;
static page_t discard_origin;
static bool discard_closes;

static void wipe_password(void)
{
    volatile char *bytes = password.text;
    for (size_t index = 0; index < sizeof(password.text); ++index) {
        bytes[index] = 0;
    }
    text_editor_start_ascii(&password, WIFI_PASSWORD_LIMIT);
}

static bool same_network(const wifi_network_t *entry)
{
    return entry->security == network.security && strcmp(entry->ssid, network.ssid) == 0;
}

static bool selected_saved(void)
{
    for (uint8_t index = 0; index < snapshot.saved_count; ++index) {
        if (same_network(&snapshot.saved[index])) {
            return true;
        }
    }
    return false;
}

static void page_to(page_t next)
{
    page = next;
    selection = 0;
    notice = NULL;
}

static void report(esp_err_t result)
{
    if (result != ESP_OK) {
        notice = result == ESP_ERR_INVALID_ARG ? "Security mode not supported" : "Wi-Fi busy or unavailable";
    }
}

static void line(int y, const char *value, uint16_t color)
{
    ui_line(MARGIN, y, BODY_WIDTH, ui_tr(value), color, UI_BG);
}

static void clean_ssid(const wifi_network_t *entry, char value[33])
{
    memcpy(value, entry->ssid, sizeof(entry->ssid));
    for (size_t index = 0; value[index] != '\0'; ++index) {
        unsigned char byte = value[index];
        if (byte < 32 || byte == 127) {
            value[index] = '?';
        }
    }
}

static void draw_row(unsigned row, const char *label, const char *detail, bool selected)
{
    int top = 26 + row * 29;
    uint16_t bg = selected ? UI_SELECTED : UI_BG;
    ESP_ERROR_CHECK(display_fill(MARGIN, top, BODY_WIDTH, 28, bg));
    ui_line(MARGIN + 5, top, BODY_WIDTH - 10, label, UI_TEXT, bg);
    if (detail) {
        ESP_ERROR_CHECK(display_text(MARGIN + 5, top + 18, detail, UI_ACCENT, bg));
    }
}

static void draw_menu(const char *const *labels, unsigned count)
{
    for (unsigned row = 0; row < MENU_COUNT; ++row) {
        ui_row(MARGIN, 26 + row * 22, BODY_WIDTH, 21, row < count ? ui_tr(labels[row]) : NULL,
               row < count && row == selection);
    }
}

static void draw_networks(void)
{
    bool saved = page == SAVED;
    unsigned count = saved ? snapshot.saved_count : snapshot.nearby_count;
    const wifi_network_t *entries = saved ? snapshot.saved : snapshot.nearby;
    if (count == 0) {
        ESP_ERROR_CHECK(display_fill(MARGIN, 26, BODY_WIDTH, 87, UI_BG));
        line(30, saved ? "No saved networks" : snapshot.scanning ? "Scanning 2.4 GHz..." : "No networks found", UI_MUTED);
        return;
    }
    unsigned selected = selection < count ? selection : 0;
    unsigned first = selected / NETWORK_ROWS * NETWORK_ROWS;
    for (unsigned row = 0; row < NETWORK_ROWS; ++row) {
        unsigned index = first + row;
        if (index >= count) {
            ESP_ERROR_CHECK(display_fill(MARGIN, 26 + row * 29, BODY_WIDTH, 28, UI_BG));
            continue;
        }
        const wifi_network_t *entry = &entries[index];
        char ssid[33];
        char detail[35];
        clean_ssid(entry, ssid);
        bool connected = snapshot.status == WIFI_STATUS_CONNECTED && snapshot.connected.security == entry->security &&
                         strcmp(snapshot.connected.ssid, entry->ssid) == 0;
        const char *security = wifi_service_security_label(entry->security);
        if (connected) {
            snprintf(detail, sizeof(detail), "%s %d dBm  Connected", security, snapshot.connected.rssi);
        } else if (!saved) {
            snprintf(detail, sizeof(detail), "%s  %d dBm", security, entry->rssi);
        } else {
            snprintf(detail, sizeof(detail), "%s", security);
        }
        draw_row(row, ssid, detail, index == selected);
    }
}

static void draw(void *context, bool new_page)
{
    wifi_service_snapshot(&snapshot);
    bool changed = new_page || page != drawn_page;
    if (changed) {
        ui_clear();
    }
    drawn_page = page;
    switch (page) {
    case MENU: {
        if (changed) {
            ui_title("Wi-Fi");
        }
        const char *labels[] = {"Scan nearby", "Saved networks", "Retry connection",
                                snapshot.status == WIFI_STATUS_OFF ? "Turn Wi-Fi on" : "Turn Wi-Fi off"};
        draw_menu(labels, MENU_COUNT);
        break;
    }
    case NEARBY:
    case SAVED:
        if (changed) {
            ui_title(page == NEARBY ? "Nearby Wi-Fi" : "Saved Wi-Fi");
        }
        draw_networks();
        break;
    case NETWORK: {
        char ssid[33];
        clean_ssid(&network, ssid);
        ui_line(MARGIN, 4, BODY_WIDTH, ssid, UI_TEXT, UI_BG);
        const char *labels[] = {"Connect", "Enter new password", "Forget network"};
        unsigned count = selected_saved() ? 3 : 1;
        draw_menu(labels, count);
        break;
    }
    case PASSWORD:
        if (changed) {
            ui_title("Wi-Fi password");
        }
        text_editor_draw(&password, true, ui_tr(notice));
        return;
    case PASSWORD_CONFIRM: {
        ui_title("Wi-Fi password");
        const char *labels[] = {"Connect", "Keep editing", "Cancel"};
        draw_menu(labels, 3);
        break;
    }
    case FORGET_CONFIRM: {
        ui_title("Forget network");
        const char *labels[] = {"Cancel", "Forget this network"};
        draw_menu(labels, 2);
        break;
    }
    case DISCARD_DRAFT: {
        ui_title("Password draft");
        const char *labels[] = {"Keep draft", "Discard draft"};
        draw_menu(labels, 2);
        break;
    }
    }
    const char *status = notice ? notice : snapshot.notice ? snapshot.notice : wifi_service_status_label(snapshot.status);
    if (*status) {
        line(117, status, UI_ACCENT);
    }
}

static unsigned item_count(void)
{
    switch (page) {
    case MENU: return MENU_COUNT;
    case NEARBY: return snapshot.nearby_count;
    case SAVED: return snapshot.saved_count;
    case NETWORK: return selected_saved() ? 3 : 1;
    case PASSWORD_CONFIRM: return 3;
    case FORGET_CONFIRM:
    case DISCARD_DRAFT: return 2;
    default: return 0;
    }
}

static void open_password(void)
{
    if (!same_network(&password_target)) {
        wipe_password();
        password_target = network;
    }
    page_to(PASSWORD);
}

static void confirm_discard(bool close_app)
{
    discard_origin = page;
    discard_closes = close_app;
    page_to(DISCARD_DRAFT);
}

static void connect_selected(bool with_password)
{
    if (network.security == WIFI_SECURITY_UNSUPPORTED) {
        notice = "Security mode not supported";
    } else if (!with_password && selected_saved()) {
        esp_err_t result = wifi_service_connect_saved(&network);
        page_to(MENU);
        report(result);
    } else if (network.security == WIFI_SECURITY_OPEN) {
        esp_err_t result = wifi_service_connect(&network, NULL);
        page_to(MENU);
        report(result);
    } else if (password.length && !same_network(&password_target)) {
        confirm_discard(false);
    } else {
        open_password();
    }
}

static void select_item(void)
{
    switch (page) {
    case MENU:
        if (selection == 0) {
            if (snapshot.status == WIFI_STATUS_OFF) {
                notice = "Turn Wi-Fi on first";
            } else {
                esp_err_t result = wifi_service_scan();
                page_to(NEARBY);
                report(result);
            }
        } else if (selection == 1) {
            page_to(SAVED);
        } else if (selection == 2) {
            report(wifi_service_retry());
        } else {
            report(wifi_service_enable(snapshot.status == WIFI_STATUS_OFF));
        }
        break;
    case NEARBY:
    case SAVED:
        if (selection < item_count()) {
            network = page == SAVED ? snapshot.saved[selection] : snapshot.nearby[selection];
            origin = page;
            page_to(NETWORK);
        }
        break;
    case NETWORK:
        if (selection == 2) {
            page_to(FORGET_CONFIRM);
        } else if (snapshot.status == WIFI_STATUS_OFF) {
            notice = "Turn Wi-Fi on first";
        } else {
            connect_selected(selection == 1);
        }
        break;
    case PASSWORD_CONFIRM:
        if (selection == 0) {
            esp_err_t result = wifi_service_connect(&network, password.text);
            if (result == ESP_ERR_INVALID_ARG) {
                page_to(PASSWORD);
                notice = "Use 8-63 ASCII or 64 hex digits";
            } else if (result == ESP_OK) {
                wipe_password();
                page_to(MENU);
            } else {
                report(result);
            }
        } else if (selection == 1) {
            page_to(PASSWORD);
        } else {
            wipe_password();
            page_to(NETWORK);
        }
        break;
    case FORGET_CONFIRM:
        if (selection == 1) {
            esp_err_t result = wifi_service_forget(&network);
            page_to(origin);
            report(result);
        } else {
            page_to(NETWORK);
        }
        break;
    case PASSWORD:
    case DISCARD_DRAFT:
        break;
    }
}

static app_action_t input(void *context, button_event_t event)
{
    if (page == PASSWORD) {
        text_input_action_t action = text_editor_handle(&password, event);
        if (action == TEXT_INPUT_FINISH) {
            page_to(PASSWORD_CONFIRM);
        } else if (action == TEXT_INPUT_BACK) {
            page_to(NETWORK);
        } else if (action == TEXT_INPUT_FULL) {
            notice = "Password is full";
        } else if (action == TEXT_INPUT_KEEP) {
            return APP_KEEP;
        } else {
            notice = NULL;
        }
        return APP_REDRAW;
    }

    if (page == DISCARD_DRAFT && (event == BUTTON_EVENT_BOTH_TAP || event == BUTTON_EVENT_BOTH_HOLD ||
                                event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD)) {
        if (selection == 1 && (event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD)) {
            wipe_password();
            if (discard_closes) {
                return APP_CLOSE;
            }
            open_password();
        } else {
            page_to(discard_origin);
        }
        return APP_REDRAW;
    }
    if (event == BUTTON_EVENT_BOTH_HOLD || (event == BUTTON_EVENT_BOTH_TAP && page == MENU)) {
        if (password.length) {
            confirm_discard(true);
            return APP_REDRAW;
        }
        return APP_CLOSE;
    }
    if (event == BUTTON_EVENT_BOTH_TAP) {
        if (page == PASSWORD_CONFIRM) {
            page_to(PASSWORD);
        } else if (page == FORGET_CONFIRM) {
            page_to(NETWORK);
        } else if (page == NETWORK) {
            page_to(origin);
        } else {
            page_to(MENU);
        }
        return APP_REDRAW;
    }
    if (event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_RIGHT_TAP) {
        unsigned count = item_count();
        if (count == 0) {
            return APP_KEEP;
        }
        selection = (selection + (event == BUTTON_EVENT_LEFT_TAP ? 1 : count - 1)) % count;
        notice = NULL;
        return APP_REDRAW;
    }
    if (event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD) {
        notice = NULL;
        select_item();
        return APP_REDRAW;
    }
    return APP_KEEP;
}

static void open(void *context)
{
    wipe_password();
    page_to(MENU);
}

static void close(void *context)
{
    wipe_password();
}

const app_t wifi_app = {
    .name = "Wi-Fi",
    .open = open,
    .close = close,
    .input = input,
    .draw = draw,
    .button_lifecycle = true,
    .private_input = true,
};

#ifdef CONFIG_TINYPC_WEATHER_TEST
#include "weather_test.h"
void test_wifi_input(void)
{
    open(NULL);
    open_password();
    test_input_screen(&wifi_app, &password, true);
    close(NULL);
}
#endif
