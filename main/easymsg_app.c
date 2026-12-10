#include "easymsg_app.h"

#include "board.h"
#include "display.h"
#include "easymsg_discovery.h"
#include "lwip/ip4_addr.h"
#include "wifi_service.h"

enum { BG = 0x1083, PANEL = 0x2126, SELECTED = 0x1acc, TEXT = 0xffff, MUTED = 0xb5f7, ACCENT = 0x6ef5 };
enum { ROWS = 3, WIDTH = BOARD_LCD_WIDTH - 16 };
static unsigned selection;
static bool details;
static easymsg_peer_t chosen;
static esp_err_t start_result;

static void open_app(void *context)
{
    selection = 0;
    details = false;
    start_result = easymsg_discovery_start();
}

static void close_app(void *context)
{
    easymsg_discovery_stop();
}

static void line(int y, const char *text, uint16_t ink, uint16_t background)
{
    ESP_ERROR_CHECK(display_utf8_line(8, y, WIDTH, &text, ink, background));
}

static void draw(void *context, bool new_page)
{
    ESP_ERROR_CHECK(display_fill(0, 0, BOARD_LCD_WIDTH, 25, PANEL));
    ESP_ERROR_CHECK(display_text_scaled(8, 5, "EasyMsg", 2, TEXT, PANEL));
    ESP_ERROR_CHECK(display_fill(0, 25, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT - 25, BG));
    if (details) {
        ip4_addr_t address = {.addr = chosen.address};
        char ip[IP4ADDR_STRLEN_MAX];
        ip4addr_ntoa_r(&address, ip, sizeof(ip));
        line(32, chosen.name[0] ? chosen.name : chosen.id, TEXT, BG);
        line(51, ip, MUTED, BG);
        line(77, "Pairing is unavailable", ACCENT, BG);
        line(118, "Both: back", MUTED, BG);
        return;
    }
    bool listening;
    unsigned count = easymsg_discovery_count(&listening);
    if (selection >= count) {
        selection = 0;
    }
    if (start_result != ESP_OK) {
        line(37, "Discovery unavailable", ACCENT, BG);
    } else if (wifi_service_status() != WIFI_STATUS_CONNECTED) {
        line(37, "Connect to Wi-Fi first", ACCENT, BG);
    } else if (count == 0) {
        line(37, listening ? "Looking for EasyMsg devices" : "Opening LAN discovery", MUTED, BG);
    }
    unsigned first = selection / ROWS * ROWS;
    for (unsigned row = 0; row < ROWS && row + first < count; ++row) {
        easymsg_peer_t peer;
        unsigned index = first + row;
        uint16_t fill = index == selection ? SELECTED : PANEL;
        if (easymsg_discovery_peer(index, &peer)) {
            ESP_ERROR_CHECK(display_fill(0, 29 + 24 * row, BOARD_LCD_WIDTH, 23, fill));
            line(31 + 24 * row, peer.name[0] ? peer.name : peer.id, TEXT, fill);
        }
    }
    if (count) {
        line(101, "Discovered devices are unverified", ACCENT, BG);
    }
    line(118, "L/R: move  Hold: info  Both: back", MUTED, BG);
}

static app_action_t input(void *context, button_event_t event)
{
    if (event == BUTTON_EVENT_BOTH_TAP || event == BUTTON_EVENT_BOTH_HOLD) {
        if (!details) {
            return APP_CLOSE;
        }
        details = false;
        return APP_REDRAW_PAGE;
    }
    if (details) {
        return APP_KEEP;
    }
    bool listening;
    unsigned count = easymsg_discovery_count(&listening);
    if (count && (event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_RIGHT_TAP)) {
        selection = (selection + (event == BUTTON_EVENT_LEFT_TAP ? 1 : count - 1)) % count;
        return APP_REDRAW;
    }
    if ((event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD) && easymsg_discovery_peer(selection, &chosen)) {
        details = true;
        return APP_REDRAW_PAGE;
    }
    return APP_KEEP;
}

const app_t easymsg_app = {.name = "EasyMsg", .open = open_app, .close = close_app, .input = input, .draw = draw};
