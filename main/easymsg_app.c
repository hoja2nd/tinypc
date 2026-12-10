#include "easymsg_app.h"

#include "board.h"
#include "display.h"
#include "easymsg_discovery.h"
#include "lwip/ip4_addr.h"
#include "ui.h"
#include "wifi_service.h"

enum { ROWS = 4, WIDTH = BOARD_LCD_WIDTH - 16 };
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
    ui_line(UI_MARGIN, y, WIDTH, text, ink, background);
}

static void draw(void *context, bool new_page)
{
    if (new_page) {
        ui_clear();
    }
    if (details) {
        ip4_addr_t address = {.addr = chosen.address};
        char ip[IP4ADDR_STRLEN_MAX];
        ip4addr_ntoa_r(&address, ip, sizeof(ip));
        line(8, chosen.name[0] ? chosen.name : chosen.id, UI_TEXT, UI_BG);
        line(38, ip, UI_MUTED, UI_BG);
        line(62, "Unverified device", UI_ACCENT, UI_BG);
        return;
    }
    if (new_page) {
        ui_title("EasyMsg");
    }
    bool listening;
    unsigned count = easymsg_discovery_count(&listening);
    if (selection >= count) {
        selection = 0;
    }
    unsigned first = selection / ROWS * ROWS;
    for (unsigned row = 0; row < ROWS; ++row) {
        easymsg_peer_t peer;
        unsigned index = first + row;
        if (easymsg_discovery_peer(index, &peer)) {
            ui_row(UI_MARGIN, 27 + 21 * row, WIDTH, 20, peer.name[0] ? peer.name : peer.id, index == selection);
        } else {
            ui_row(UI_MARGIN, 27 + 21 * row, WIDTH, 20, NULL, false);
        }
    }
    if (count == 0) {
        const char *status = start_result != ESP_OK ? "Discovery unavailable" :
            wifi_service_status() != WIFI_STATUS_CONNECTED ? "Wi-Fi disconnected" :
            listening ? "Searching LAN..." : "Opening LAN discovery";
        line(29, status, UI_MUTED, UI_BG);
    }
    line(117, count ? "Unverified devices" : "", UI_ACCENT, UI_BG);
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
