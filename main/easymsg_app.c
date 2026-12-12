#include "easymsg_app.h"

#include <string.h>
#include "board.h"
#include "display.h"
#include "easymsg_service.h"
#include "text_editor.h"
#include "ui.h"
#include "utf8.h"
#include "wifi_service.h"

enum {
    ROWS = 4, WIDTH = BOARD_LCD_WIDTH - 16,
    CHAT_TOP = UI_HEADER, CHAT_BOTTOM = 114, BUBBLE_PADDING = 6, BUBBLE_GAP = 4,
    BUBBLE_LINE = 16, BUBBLE_TEXT_WIDTH = 176, BUBBLE_LINES = 4,
    // EasyMsg's dark indigo Material palette, converted to the ST7789's RGB565.
    CHAT_BG = 0x1083, CHAT_TEXT = 0xe71d, CHAT_MUTED = 0xc63a,
    BUBBLE_SENT = 0x3a0f, BUBBLE_RECEIVED = 0x2945,
};
_Static_assert(CHAT_BOTTOM - CHAT_TOP >= BUBBLE_LINES * BUBBLE_LINE + 2 * BUBBLE_PADDING, "Chat bubble must fit");
typedef enum { DEVICES, DEVICE_MENU, MESSAGES, COMPOSE, COMPARE, DISCARD, DELETE_DEVICE } view_t;

static view_t page, before_pair;
static unsigned selection, older;
static size_t message_offset, next_offset;
static uint32_t message_order;
static bool at_latest;
static easymsg_peer_t chosen;
static text_editor_t draft;
static char draft_peer[65];
static esp_err_t start_result;
static const char *notice;
static bool page_changed;
static bool discard_closes;
static bool saving_draft;

static struct {
    uint32_t order;
    size_t offset;
    unsigned older;
    easymsg_delivery_t delivery;
    bool online;
} painted_chat;

static void go(view_t next)
{
    page = next;
    selection = 0;
    notice = NULL;
    page_changed = true;
}

static void open_app(void *context)
{
    go(DEVICES);
    older = 0;
    saving_draft = false;
    draft_peer[0] = '\0';
    text_editor_start_ascii(&draft, TEXT_EDITOR_LIMIT);
    start_result = easymsg_service_start();
    if (start_result == ESP_OK) {
        start_result = easymsg_discovery_start();
        if (start_result != ESP_OK) {
            easymsg_service_stop();
        }
    }
}

static void close_app(void *context)
{
    easymsg_discovery_stop();
    easymsg_service_stop();
    text_editor_start(&draft);
    memset(&chosen, 0, sizeof(chosen));
}

static const char *name(const easymsg_peer_t *peer)
{
    return peer->name[0] ? peer->name : peer->id;
}

static void open_messages(void)
{
    older = 0;
    message_order = 0;
    message_offset = next_offset = 0;
    at_latest = true;
    go(MESSAGES);
}

static void line(int y, const char *text, uint16_t ink)
{
    ui_line(UI_MARGIN, y, WIDTH, ui_tr(text), ink, UI_BG);
}

static bool registered_id(const char *id)
{
    easymsg_peer_t saved;
    for (unsigned i = 0; easymsg_service_trusted(i, &saved); ++i) {
        if (!strcmp(saved.id, id)) {
            return true;
        }
    }
    return false;
}

static unsigned rows(void)
{
    easymsg_peer_t peer;
    unsigned count = 0;
    while (easymsg_service_trusted(count, &peer)) {
        ++count;
    }
    bool listening;
    unsigned nearby = easymsg_discovery_count(&listening);
    for (unsigned i = 0; i < nearby && easymsg_discovery_peer(i, &peer); ++i) {
        count += !registered_id(peer.id);
    }
    return count;
}

static bool device(unsigned index, easymsg_peer_t *peer, bool *registered)
{
    unsigned trusted = 0;
    while (easymsg_service_trusted(trusted, peer)) {
        if (trusted++ == index) {
            *registered = true;
            return true;
        }
    }
    *registered = false;
    for (unsigned i = 0; easymsg_discovery_peer(i, peer); ++i) {
        if (!registered_id(peer->id) && trusted++ == index) {
            return true;
        }
    }
    return false;
}

static bool connected(const easymsg_snapshot_t *snapshot, const char *id)
{
    for (unsigned i = 0; i < EASYMSG_CONNECTION_LIMIT; ++i) {
        if (snapshot->connected[i][0] && !strcmp(snapshot->connected[i], id)) {
            return true;
        }
    }
    return false;
}

static bool request(easymsg_action_t action, const easymsg_peer_t *peer, const char *text)
{
    bool queued = easymsg_service_action(action, peer, text);
    notice = queued ? NULL : "EasyMsg busy";
    return queued;
}

static void draw_devices(const easymsg_snapshot_t *snapshot)
{
    unsigned count = rows();
    if (selection >= count) {
        selection = 0;
    }
    unsigned first = selection / ROWS * ROWS;
    for (unsigned row = 0; row < ROWS; ++row) {
        unsigned index = first + row;
        easymsg_peer_t peer;
        bool registered;
        bool found = device(index, &peer, &registered);
        ui_row(UI_MARGIN, 27 + 21 * row, WIDTH, 20, found ? name(&peer) : NULL, found && index == selection);
        if (found && registered) {
            ESP_ERROR_CHECK(display_fill(226, 35 + 21 * row, 4, 4, connected(snapshot, peer.id) ? UI_ACCENT : UI_MUTED));
        }
    }
    const char *status = notice ? notice : snapshot->notice;
    if (!status && !count) {
        status = start_result != ESP_OK ? "EasyMsg unavailable" :
                 wifi_service_status() == WIFI_STATUS_CONNECTED ? "Searching LAN..." : "Wi-Fi disconnected";
    }
    line(117, status ? status : "", UI_MUTED);
}

typedef struct {
    int x, y, height, width;
    bool sent;
} bubble_t;

static void bubble_row(void *context, int x, int y, int width, uint16_t *pixels)
{
    const bubble_t *bubble = context;
    int row = y - bubble->y;
    int edge = row < bubble->height - row - 1 ? row : bubble->height - row - 1;
    int inset = edge == 0 ? 4 : edge == 1 ? 2 : edge == 2 ? 1 : 0;
    int left = bubble->x + inset + (bubble->sent ? 0 : 4);
    int right = bubble->x + bubble->width - inset - (bubble->sent ? 4 : 0);
    if (row >= bubble->height - 4) {
        if (bubble->sent) {
            right = bubble->x + bubble->width - edge;
        } else {
            left = bubble->x + edge;
        }
    }
    uint16_t ink = bubble->sent ? BUBBLE_SENT : BUBBLE_RECEIVED;
    for (int col = 0; col < width; ++col) {
        pixels[col] = x + col >= left && x + col < right ? ink : CHAT_BG;
    }
}

static const char *bubble_end(const char *start, int limit, int *lines, int *width)
{
    const char *cursor = start;
    *lines = 0;
    *width = 16;
    while (*cursor && *lines < limit) {
        const char *end = display_ui_next_line(cursor, BUBBLE_TEXT_WIDTH);
        int cells = 0;
        while (cursor < end) {
            uint32_t cp = utf8_next(&cursor);
            cells += cp == '\n' ? 0 : cp >= 0xac00 && cp <= 0xd7a3 ? 16 : 8;
        }
        if (cells > *width) {
            *width = cells;
        }
        ++*lines;
    }
    return cursor;
}

static size_t preceding_segment(const char *text, size_t offset)
{
    size_t previous = 0;
    for (const char *cursor = text; *cursor && (size_t)(cursor - text) < offset;) {
        previous = (size_t)(cursor - text);
        int lines, width;
        cursor = bubble_end(cursor, BUBBLE_LINES, &lines, &width);
    }
    return previous;
}

static bool read_visible(easymsg_message_t *message)
{
    if (at_latest || !message_order) {
        return easymsg_service_read(chosen.id, older, message);
    }
    // Keep the same message in view when a new arrival shifts the history indices.
    for (unsigned index = 0; easymsg_service_read(chosen.id, index, message); ++index) {
        older = index;
        if (message->order == message_order) {
            break;
        }
    }
    return message->order != 0;
}

static void draw_bubble(const char *cursor, int lines, int text_width, int bottom, bool sent)
{
    int width = text_width + 2 * BUBBLE_PADDING + 4;
    int height = lines * BUBBLE_LINE + 2 * BUBBLE_PADDING;
    bubble_t bubble = {
        .x = sent ? BOARD_LCD_WIDTH - UI_MARGIN - width : UI_MARGIN,
        .y = bottom - height, .height = height, .width = width, .sent = sent,
    };
    ESP_ERROR_CHECK(display_draw_rows(bubble.x, bubble.y, width, height, bubble_row, &bubble));
    uint16_t background = sent ? BUBBLE_SENT : BUBBLE_RECEIVED;
    int text_x = bubble.x + BUBBLE_PADDING + (sent ? 0 : 4);
    for (int i = 0; i < lines; ++i) {
        int text_y = bubble.y + BUBBLE_PADDING + i * BUBBLE_LINE;
        ESP_ERROR_CHECK(display_ui_line(text_x, text_y, text_width, &cursor, CHAT_TEXT, background));
    }
}

static void draw_messages(const easymsg_snapshot_t *snapshot, bool force)
{
    easymsg_message_t message = {0};
    bool found = read_visible(&message);
    uint32_t order = found ? message.order : 0;
    easymsg_delivery_t delivery = found ? message.delivery : EASYMSG_RECEIVED;
    bool online = connected(snapshot, chosen.id);
    if (order != message_order) {
        message_offset = found && (at_latest || message_offset == SIZE_MAX) ?
                         preceding_segment(message.text, SIZE_MAX) : 0;
        message_order = order;
    } else if (found && message_offset == SIZE_MAX) {
        message_offset = preceding_segment(message.text, SIZE_MAX);
    }
    if (!force && painted_chat.order == order && painted_chat.older == older &&
        painted_chat.offset == message_offset && painted_chat.delivery == delivery && painted_chat.online == online) {
        return;
    }
    painted_chat.order = order;
    painted_chat.older = older;
    painted_chat.offset = message_offset;
    painted_chat.delivery = delivery;
    painted_chat.online = online;
    ESP_ERROR_CHECK(display_fill(0, CHAT_TOP, BOARD_LCD_WIDTH, BOARD_LCD_HEIGHT - CHAT_TOP, CHAT_BG));
    next_offset = 0;
    if (!found) {
        ui_line(UI_MARGIN, CHAT_TOP + 6, WIDTH, ui_tr("No messages"), CHAT_MUTED, CHAT_BG);
        ui_line(UI_MARGIN, 117, WIDTH, ui_tr(online ? "Connected" : "Offline"), CHAT_MUTED, CHAT_BG);
        return;
    }
    const char *start = message.text + message_offset;
    int lines, width;
    const char *end = bubble_end(start, BUBBLE_LINES, &lines, &width);
    int bottom = CHAT_BOTTOM;
    draw_bubble(start, lines ? lines : 1, width, bottom, delivery != EASYMSG_RECEIVED);
    next_offset = *end ? end - message.text : 0;
    at_latest = older == 0 && !next_offset;
    bottom -= (lines ? lines : 1) * BUBBLE_LINE + 2 * BUBBLE_PADDING + BUBBLE_GAP;
    if (!message_offset) {
        for (unsigned i = older + 1; bottom - CHAT_TOP >= BUBBLE_LINE + 2 * BUBBLE_PADDING; ++i) {
            if (!easymsg_service_read(chosen.id, i, &message)) {
                break;
            }
            int available = (bottom - CHAT_TOP - 2 * BUBBLE_PADDING) / BUBBLE_LINE;
            if (*bubble_end(message.text, available, &lines, &width) || !lines) {
                break;
            }
            draw_bubble(message.text, lines, width, bottom, message.delivery != EASYMSG_RECEIVED);
            bottom -= lines * BUBBLE_LINE + 2 * BUBBLE_PADDING + BUBBLE_GAP;
        }
    }
    static const char *const labels[] = {"Received", "Pending", "Delivered", "Sent"};
    ui_line(UI_MARGIN, 117, WIDTH, ui_tr(next_offset ? "Message continues" : labels[delivery]), CHAT_MUTED, CHAT_BG);
}

static void move_to_older(void)
{
    easymsg_message_t message;
    if (message_offset && message_offset != SIZE_MAX &&
        easymsg_service_read(chosen.id, older, &message) && message.order == message_order) {
        at_latest = false;
        message_offset = preceding_segment(message.text, message_offset);
    } else if (easymsg_service_read(chosen.id, older + 1, &message)) {
        ++older;
        at_latest = false;
        message_order = 0;
        message_offset = SIZE_MAX;
    }
}

static bool move_to_newer(void)
{
    if (next_offset) {
        message_offset = next_offset;
        at_latest = false;
        return true;
    }
    if (!older) {
        return false;
    }
    --older;
    message_order = 0;
    message_offset = 0;
    at_latest = false;
    return true;
}

static void draw(void *context, bool new_page)
{
    easymsg_snapshot_t snapshot;
    easymsg_service_snapshot(&snapshot);
    if (saving_draft && snapshot.send_saved) {
        saving_draft = false;
        if (snapshot.send_saved > 0) {
            text_editor_start_ascii(&draft, TEXT_EDITOR_LIMIT);
            open_messages();
        } else {
            notice = "Could not queue message";
        }
    }
    if (snapshot.code[0] && page != COMPARE && page != COMPOSE && page != DISCARD && page != DELETE_DEVICE) {
        before_pair = page;
        go(COMPARE);
    } else if (!snapshot.code[0] && page == COMPARE) {
        go(before_pair);
    }
    bool redraw = new_page || page_changed;
    if (redraw) {
        if (page == MESSAGES) {
            ESP_ERROR_CHECK(display_fill(0, 0, BOARD_LCD_WIDTH, UI_HEADER, CHAT_BG));
            ui_line(UI_MARGIN, 4, WIDTH, name(&chosen), CHAT_TEXT, CHAT_BG);
        } else {
            ui_clear();
            ui_title_text(page == DEVICES ? "EasyMsg" : page == COMPARE ? name(&snapshot.pairing) : name(&chosen));
        }
        page_changed = false;
    }
    switch (page) {
    case DEVICES:
        draw_devices(&snapshot);
        break;
    case COMPARE:
        ESP_ERROR_CHECK(display_text_scaled(84, 36, snapshot.code, 2, UI_ACCENT, UI_BG));
        ui_row(UI_MARGIN, 70, WIDTH, 20, ui_tr("Reject"), selection == 0);
        ui_row(UI_MARGIN, 92, WIDTH, 20, ui_tr("Codes match"), selection == 1);
        line(117, snapshot.notice ? snapshot.notice : "", UI_MUTED);
        break;
    case DEVICE_MENU: {
        static const char *const choices[] = {"Messages", "Delete device"};
        for (unsigned i = 0; i < 2; ++i) {
            ui_row(UI_MARGIN, 27 + 24 * i, WIDTH, 23, ui_tr(choices[i]), i == selection);
        }
        line(117, notice ? notice : connected(&snapshot, chosen.id) ? "Connected" : "Offline", UI_MUTED);
        break;
    }
    case MESSAGES:
        draw_messages(&snapshot, redraw);
        break;
    case COMPOSE:
        text_editor_draw(&draft, false, ui_tr(notice));
        break;
    case DISCARD:
        line(31, "Discard unsent draft?", UI_ACCENT);
        ui_row(UI_MARGIN, 59, WIDTH, 23, ui_tr("Keep editing"), selection == 0);
        ui_row(UI_MARGIN, 86, WIDTH, 23, ui_tr("Discard"), selection == 1);
        break;
    case DELETE_DEVICE:
        line(31, "Delete this device?", UI_ACCENT);
        ui_row(UI_MARGIN, 59, WIDTH, 23, ui_tr("Keep device"), selection == 0);
        ui_row(UI_MARGIN, 86, WIDTH, 23, ui_tr("Delete device"), selection == 1);
        break;
    }
}

static app_action_t edit(button_event_t event)
{
    if (saving_draft) {
        return APP_KEEP;
    }
    text_input_action_t result = text_editor_handle(&draft, event);
    if (result == TEXT_INPUT_BACK) {
        go(MESSAGES);
    } else if (result == TEXT_INPUT_FINISH) {
        if (!draft.length) {
            notice = "Message is empty";
        } else {
            if (request(EASYMSG_SEND, &chosen, draft.text)) {
                saving_draft = true;
                notice = "Queueing message...";
            }
        }
    } else if (result == TEXT_INPUT_FULL) {
        notice = "Message is full";
    } else if (result == TEXT_INPUT_REDRAW) {
        notice = NULL;
    }
    return result == TEXT_INPUT_KEEP ? APP_KEEP : APP_REDRAW;
}

static app_action_t input(void *context, button_event_t event)
{
    if (page == COMPOSE) {
        return edit(event);
    }
    bool back = event == BUTTON_EVENT_BOTH_TAP || event == BUTTON_EVENT_BOTH_HOLD;
    bool select = event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD;
    bool move = event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_RIGHT_TAP;
    if (page == COMPARE) {
        if (back || select) {
            request(select && selection == 1 ? EASYMSG_APPROVE : EASYMSG_DENY, NULL, NULL);
        } else if (move) {
            selection ^= 1;
        }
    } else if (page == DISCARD) {
        if (move) {
            selection ^= 1;
        } else if (back || select) {
            if (select && selection == 1) {
                text_editor_start_ascii(&draft, TEXT_EDITOR_LIMIT);
                if (discard_closes) {
                    return APP_CLOSE;
                }
                strcpy(draft_peer, chosen.id);
                go(COMPOSE);
            } else {
                go(discard_closes ? DEVICES : MESSAGES);
            }
        }
    } else if (page == DELETE_DEVICE) {
        if (move) {
            selection ^= 1;
        } else if (back || (select && selection == 0)) {
            go(DEVICE_MENU);
        } else if (select && request(EASYMSG_REMOVE, &chosen, NULL)) {
            if (!strcmp(draft_peer, chosen.id)) {
                text_editor_start_ascii(&draft, TEXT_EDITOR_LIMIT);
                draft_peer[0] = '\0';
            }
            go(DEVICES);
        }
    } else if (page == DEVICES) {
        if (back) {
            if (!draft.length) {
                return APP_CLOSE;
            }
            discard_closes = true;
            go(DISCARD);
        } else if (move) {
            unsigned count = rows();
            selection = count ? (selection + (event == BUTTON_EVENT_LEFT_TAP ? 1 : count - 1)) % count : 0;
        } else if (select) {
            bool registered;
            if (device(selection, &chosen, &registered)) {
                if (registered) {
                    go(DEVICE_MENU);
                    request(EASYMSG_CONNECT, &chosen, NULL);
                } else {
                    request(EASYMSG_PAIR, &chosen, NULL);
                }
            }
        }
    } else if (page == DEVICE_MENU) {
        if (back) {
            go(DEVICES);
        } else if (move) {
            selection ^= 1;
        } else if (select && selection == 0) {
            open_messages();
        } else if (select) {
            go(DELETE_DEVICE);
        }
    } else if (page == MESSAGES) {
        if (event == BUTTON_EVENT_BOTH_HOLD) {
            request(EASYMSG_RETRY, &chosen, NULL);
        } else if (back) {
            go(DEVICE_MENU);
        } else if (event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_LEFT_HOLD) {
            if (move_to_newer()) {
                return APP_REDRAW;
            }
            if (draft.length && strcmp(draft_peer, chosen.id)) {
                discard_closes = false;
                go(DISCARD);
            } else {
                strcpy(draft_peer, chosen.id);
                go(COMPOSE);
            }
        } else if (event == BUTTON_EVENT_RIGHT_TAP || event == BUTTON_EVENT_RIGHT_HOLD) {
            move_to_older();
        }
    }
    return back || select || move ? APP_REDRAW : APP_KEEP;
}

const app_t easymsg_app = {.name = "EasyMsg", .open = open_app, .close = close_app, .input = input, .draw = draw,
                          .button_lifecycle = true, .private_input = true};

#if CONFIG_TINYPC_NETWORK_TESTS
#include <assert.h>
#include "esp_log.h"

void easymsg_app_test_history(void)
{
    open_messages();
    older = 2;
    next_offset = 72;
    assert(input(NULL, BUTTON_EVENT_LEFT_TAP) == APP_REDRAW && page == MESSAGES &&
           older == 2 && message_offset == 72);
    next_offset = 0;
    assert(input(NULL, BUTTON_EVENT_LEFT_TAP) == APP_REDRAW && page == MESSAGES && older == 1);
    assert(input(NULL, BUTTON_EVENT_LEFT_HOLD) == APP_REDRAW && page == MESSAGES && older == 0);
    text_editor_start_ascii(&draft, TEXT_EDITOR_LIMIT);
    assert(input(NULL, BUTTON_EVENT_LEFT_TAP) == APP_REDRAW && page == COMPOSE);
    ESP_LOGI("easymsg", "CHAT_SCROLL_BEFORE_COMPOSE_PASS");
}
#endif

#ifdef CONFIG_TINYPC_WEATHER_TEST
#include "weather_test.h"
void test_easymsg_input(void)
{
    text_editor_start_ascii(&draft, TEXT_EDITOR_LIMIT);
    go(COMPOSE);
    test_input_screen(&easymsg_app, &draft, false);
    assert(page == MESSAGES && !saving_draft);
    text_editor_start(&draft);
    go(DEVICES);
}
#endif
