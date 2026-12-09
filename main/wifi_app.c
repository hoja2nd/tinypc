#include "wifi_app.h"

#include <stdio.h>
#include <string.h>
#include "board.h"
#include "display.h"
#include "text_editor.h"
#include "wifi_service.h"

enum { BG = 0x1083, PANEL = 0x2126, SELECTED = 0x1acc, TEXT = 0xffff, MUTED = 0xb5f7, ACCENT = 0x6ef5 };
enum { MARGIN = 8, BODY_WIDTH = BOARD_LCD_WIDTH - 2 * MARGIN, ROWS = 3, MENU_COUNT = 4 };
typedef enum { MENU, NEARBY, SAVED, NETWORK, PASSWORD, PASSWORD_CONFIRM, FORGET_CONFIRM } page_t;

static page_t page;
static page_t origin;
static unsigned selection;
static wifi_network_t network;
static wifi_snapshot_t snapshot;
static text_editor_t password;
static const char *notice;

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
    ESP_ERROR_CHECK(display_text(MARGIN, y, value, color, BG));
}

static void title(const char *value)
{
    ESP_ERROR_CHECK(display_fill(0, 0, BOARD_LCD_WIDTH, 25, PANEL));
    ESP_ERROR_CHECK(display_text_scaled(MARGIN, 5, value, 2, TEXT, PANEL));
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
    int top = 29 + row * 25;
    uint16_t bg = selected ? SELECTED : PANEL;
    ESP_ERROR_CHECK(display_fill(MARGIN, top, BODY_WIDTH, 24, bg));
    ESP_ERROR_CHECK(display_utf8_line(MARGIN + 5, top, BODY_WIDTH - 10, &label, TEXT, bg));
    if (detail) {
        ESP_ERROR_CHECK(display_text(MARGIN + 5, top + 16, detail, ACCENT, bg));
    }
}

static void draw_menu(const char *const *labels, unsigned count)
{
    unsigned first = selection / ROWS * ROWS;
    for (unsigned row = 0; row < ROWS && first + row < count; ++row) {
        unsigned index = first + row;
        draw_row(row, labels[index], NULL, index == selection);
    }
}

static void draw_networks(void)
{
    bool saved = page == SAVED;
    unsigned count = saved ? snapshot.saved_count : snapshot.nearby_count;
    const wifi_network_t *entries = saved ? snapshot.saved : snapshot.nearby;
    if (count == 0) {
        line(46, saved ? "No saved networks" : snapshot.scanning ? "Scanning 2.4 GHz..." : "No networks found", MUTED);
        return;
    }
    unsigned selected = selection < count ? selection : 0;
    unsigned first = selected / ROWS * ROWS;
    for (unsigned row = 0; row < ROWS && first + row < count; ++row) {
        unsigned index = first + row;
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
    ESP_ERROR_CHECK(display_fill(0, 25, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT - 25, BG));
    switch (page) {
    case MENU: {
        title("Wi-Fi");
        const char *labels[] = {"Scan nearby", "Saved networks", "Retry connection",
                                snapshot.status == WIFI_STATUS_OFF ? "Turn Wi-Fi on" : "Turn Wi-Fi off"};
        draw_menu(labels, MENU_COUNT);
        break;
    }
    case NEARBY:
    case SAVED:
        title(page == NEARBY ? "Nearby Wi-Fi" : "Saved Wi-Fi");
        draw_networks();
        break;
    case NETWORK: {
        title("Network");
        const char *labels[] = {"Connect", "Enter new password", "Forget network"};
        unsigned count = selected_saved() ? 3 : 1;
        draw_menu(labels, count);
        break;
    }
    case PASSWORD:
        title("Wi-Fi password");
        text_editor_draw(&password, true, notice);
        return;
    case PASSWORD_CONFIRM: {
        title("Confirm password");
        const char *labels[] = {"Connect", "Keep editing", "Cancel"};
        draw_menu(labels, 3);
        break;
    }
    case FORGET_CONFIRM: {
        title("Forget network");
        const char *labels[] = {"Cancel", "Forget this network"};
        draw_menu(labels, 2);
        break;
    }
    }
    const char *status = notice ? notice : snapshot.notice ? snapshot.notice : wifi_service_status_label(snapshot.status);
    line(108, status, ACCENT);
    line(121, "L/R: move   Hold: select   Both: back", MUTED);
}

static unsigned item_count(void)
{
    switch (page) {
    case MENU: return MENU_COUNT;
    case NEARBY: return snapshot.nearby_count;
    case SAVED: return snapshot.saved_count;
    case NETWORK: return selected_saved() ? 3 : 1;
    case PASSWORD_CONFIRM: return 3;
    case FORGET_CONFIRM: return 2;
    default: return 0;
    }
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
    } else {
        wipe_password();
        page_to(PASSWORD);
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
        break;
    }
}

static app_action_t input(void *context, button_event_t event)
{
    if (page == PASSWORD) {
        text_input_action_t action = text_editor_handle(&password, event);
        if (action == TEXT_INPUT_FINISH) {
            page_to(PASSWORD_CONFIRM);
        } else if (action == TEXT_INPUT_FULL) {
            notice = "Password is full";
        } else if (action == TEXT_INPUT_KEEP) {
            return APP_KEEP;
        } else {
            notice = NULL;
        }
        return APP_REDRAW;
    }

    if (event == BUTTON_EVENT_BOTH_HOLD || (event == BUTTON_EVENT_BOTH_TAP && page == MENU)) {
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
