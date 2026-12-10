#include "web_app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "board.h"
#include "button_events.h"
#include "display.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "storage.h"
#include "text_editor.h"
#include "ui.h"
#include "web_fetch.h"

enum { WIDTH = BOARD_LCD_WIDTH - 16, LIST_LIMIT = 6, MENU_ROWS = 5, PAGE_ROWS = 6 };
typedef enum { MENU, ADDRESS, SEARCH, LOADING, PAGE, LINKS, HISTORY, FAVORITES, RESULTS, DISCARD_DRAFTS } view_t;
typedef enum { NEW_PAGE, BACK_PAGE, CURRENT_PAGE, SEARCH_REQUEST, RESULT_TARGET } navigation_t;
typedef enum { OPEN_URL, FIND_ON_WEB, READ, GO_BACK, RELOAD, SHOW_LINKS, SHOW_HISTORY, SHOW_FAVORITES, TOGGLE_FAVORITE, SHOW_RESULTS, ITEMS } item_t;

typedef struct {
    unsigned count;
    char urls[LIST_LIMIT][WEB_URL_LIMIT + 1];
} urls_t;

typedef struct {
    char address[WEB_URL_LIMIT + 1];
    char error[64];
    atomic_bool cancelled;
    navigation_t action;
    bool loaded;
    union {
        web_document_t document;
        web_search_results_t results;
    };
} fetch_job_t;

typedef struct {
    urls_t history;
    urls_t favorites;
    urls_t back;
    fetch_job_t *current;
    fetch_job_t *search;
    text_editor_t editors[2];
    bool draft_pending[2];
    bool from_search;
    view_t view;
    view_t loading_from;
    unsigned selected;
    unsigned selected_result;
    size_t offset;
    char notice[64];
} browser_t;

#if CONFIG_TINYPC_NETWORK_TESTS
static const char *const history_name = "web-history-test.v1";
static const char *const test_queries[] = {"ESP32", "Minecraft", "Wikipedia"};
static atomic_uint test_query;

bool web_app_test_queue_query(const char *query)
{
    for (unsigned i = 0; i < sizeof(test_queries) / sizeof(test_queries[0]); ++i) {
        if (strcmp(query, test_queries[i]) == 0) {
            atomic_store(&test_query, i + 1);
            return button_events_notify_app();
        }
    }
    return false;
}
#else
static const char *const history_name = "web-history.v1";
#endif
static const char *const favorites_name = "web-favorites.v1";
static browser_t *browser;
static fetch_job_t *running;
static fetch_job_t *finished;
static portMUX_TYPE job_lock = portMUX_INITIALIZER_UNLOCKED;

static void release_job(fetch_job_t *job)
{
    if (job) {
        if (job->action != SEARCH_REQUEST) {
            free(job->document.image.pixels);
        }
        free(job);
    }
}

static void read_list(urls_t *list, const char *name)
{
    size_t bytes;
    if (storage_read(name, list, sizeof(*list), &bytes) != ESP_OK || bytes != sizeof(*list) || list->count > LIST_LIMIT) {
        *list = (urls_t){0};
        return;
    }
    for (unsigned index = 0; index < list->count; ++index) {
        if (!memchr(list->urls[index], '\0', sizeof(list->urls[index]))) {
            list->count = 0;
            return;
        }
    }
}

static int url_index(const urls_t *list, const char *url)
{
    for (unsigned index = 0; index < list->count; ++index) {
        if (strcmp(list->urls[index], url) == 0) {
            return (int)index;
        }
    }
    return -1;
}

static void push(urls_t *list, const char *url, bool unique)
{
    int current = unique ? url_index(list, url) : -1;
    unsigned shift = current >= 0 ? (unsigned)current : list->count < LIST_LIMIT ? list->count : LIST_LIMIT - 1;
    memmove(list->urls + 1, list->urls, shift * sizeof(list->urls[0]));
    strcpy(list->urls[0], url);
    if (current < 0 && list->count < LIST_LIMIT) {
        ++list->count;
    }
}

static void remove_url(urls_t *list, unsigned index)
{
    --list->count;
    memmove(list->urls + index, list->urls + index + 1, (list->count - index) * sizeof(list->urls[0]));
    memset(list->urls[list->count], 0, sizeof(list->urls[0]));
}

static void view(view_t next)
{
    browser->view = next;
    browser->selected = 0;
    browser->notice[0] = '\0';
}

static void fetch_task(void *context)
{
    fetch_job_t *job = context;
    int64_t start = esp_timer_get_time();
    job->loaded = job->action == SEARCH_REQUEST ?
        web_search_fetch(&job->results, job->address, &job->cancelled, job->error) :
        web_fetch(&job->document, job->address, &job->cancelled, job->error);
    unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI("web", "FETCH ok=%d ms=%lld heap=%u minimum=%u largest=%u", job->loaded,
             (long long)((esp_timer_get_time() - start) / 1000), (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps));
    portENTER_CRITICAL(&job_lock);
    bool cancelled = atomic_load(&job->cancelled);
    running = NULL;
    if (!cancelled) {
        finished = job;
    }
    portEXIT_CRITICAL(&job_lock);
    if (cancelled) {
        release_job(job);
    } else {
        while (!button_events_notify_app()) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
    }
    vTaskDelete(NULL);
}

static void cancel_fetch(void)
{
    portENTER_CRITICAL(&job_lock);
    if (running) {
        atomic_store(&running->cancelled, true);
    }
    fetch_job_t *discard = finished;
    finished = NULL;
    portEXIT_CRITICAL(&job_lock);
    release_job(discard);
}

static void begin(const char *address, navigation_t action)
{
    portENTER_CRITICAL(&job_lock);
    bool busy = running || finished;
    portEXIT_CRITICAL(&job_lock);
    if (busy) {
        strcpy(browser->notice, "Previous request is closing");
        return;
    }
    fetch_job_t *job = calloc(1, sizeof(*job));
    if (!job) {
        strcpy(browser->notice, "Out of memory");
        return;
    }
    strcpy(job->address, address);
    atomic_init(&job->cancelled, false);
    job->action = action;
    portENTER_CRITICAL(&job_lock);
    running = job;
    portEXIT_CRITICAL(&job_lock);
    if (xTaskCreate(fetch_task, "web-fetch", 8192, job, tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        portENTER_CRITICAL(&job_lock);
        running = NULL;
        portEXIT_CRITICAL(&job_lock);
        release_job(job);
        strcpy(browser->notice, "Out of memory");
        return;
    }
    browser->loading_from = browser->view;
    view(LOADING);
}

static void receive_page(void)
{
    portENTER_CRITICAL(&job_lock);
    fetch_job_t *job = finished;
    finished = NULL;
    portEXIT_CRITICAL(&job_lock);
    if (!job) {
        return;
    }
    if (!job->loaded) {
        view(job->action == SEARCH_REQUEST ? SEARCH : job->action == RESULT_TARGET ? RESULTS : MENU);
        strcpy(browser->notice, job->error);
        release_job(job);
        return;
    }
    if (job->action == SEARCH_REQUEST) {
        release_job(browser->search);
        browser->search = job;
        browser->selected_result = 0;
        view(RESULTS);
#if CONFIG_TINYPC_NETWORK_TESTS
        ESP_LOGI("web", "SEARCH_RESULTS_VIEW count=%u", job->results.count);
        for (unsigned i = 0; i < job->results.count; ++i) {
            const web_search_result_t *hit = &job->results.items[i];
            const char *host = strstr(hit->url, "://") + 3;
            ESP_LOGI("web", "SEARCH_HIT index=%u host=%.*s title=%u snippet=%u", i, (int)strcspn(host, "/?"), host,
                     (unsigned)strlen(hit->title), (unsigned)strlen(hit->snippet));
        }
#endif
        return;
    }
    if (job->action == BACK_PAGE && browser->back.count) {
        remove_url(&browser->back, 0);
    } else if ((job->action == NEW_PAGE || job->action == RESULT_TARGET) && browser->current &&
               strcmp(browser->current->document.address, job->document.address)) {
        push(&browser->back, browser->current->document.address, false);
    }
    release_job(browser->current);
    browser->current = job;
    browser->from_search = job->action == RESULT_TARGET;
    browser->offset = 0;
    view(PAGE);
#if CONFIG_TINYPC_NETWORK_TESTS
    if (browser->from_search) {
        ESP_LOGI("web", "SEARCH_TARGET_VIEW text=%u image=%d",
                 (unsigned)strlen(job->document.body), job->document.image.pixels != NULL);
    }
#endif
    if (!browser->history.count || strcmp(browser->history.urls[0], job->document.address) != 0) {
        push(&browser->history, job->document.address, true);
        if (storage_replace(history_name, &browser->history, sizeof(browser->history)) != ESP_OK) {
            strcpy(browser->notice, "History could not be saved");
        }
    }
}

static void open_browser(void *context)
{
    browser = calloc(1, sizeof(*browser));
    if (browser) {
        text_editor_start_ascii(&browser->editors[0], TEXT_EDITOR_LIMIT);
        text_editor_start_ascii(&browser->editors[1], TEXT_EDITOR_LIMIT);
        read_list(&browser->history, history_name);
        read_list(&browser->favorites, favorites_name);
    }
}

static void close_browser(void *context)
{
    cancel_fetch();
    if (browser) {
        release_job(browser->current);
        release_job(browser->search);
        free(browser);
        browser = NULL;
    }
}

static void line(int y, const char *text, uint16_t color, uint16_t background)
{
    ui_line(8, y, WIDTH, text, color, background);
}

static unsigned rows(void)
{
    switch (browser->view) {
    case MENU: return ITEMS;
    case DISCARD_DRAFTS: return 2;
    case LINKS:
        return browser->current ? browser->current->document.link_count + browser->current->document.image_count : 0;
    case HISTORY: return browser->history.count;
    case FAVORITES: return browser->favorites.count;
    default: return 0;
    }
}

static const char *item(unsigned index)
{
    if (browser->view == DISCARD_DRAFTS) {
        return index == 0 ? "Keep drafts" : "Discard drafts";
    }
    if (browser->view == LINKS) {
        const web_document_t *doc = &browser->current->document;
        if (index >= doc->link_count) {
            static char label[WEB_URL_LIMIT + 8];
            const char *url = doc->images[index - doc->link_count].href;
            const char *file = strrchr(url, '/');
            snprintf(label, sizeof(label), "Image %s", file && file[1] ? file + 1 : url);
            return label;
        }
        const web_link_t *link = &doc->links[index];
        return link->label[0] ? link->label : link->href;
    }
    if (browser->view == HISTORY || browser->view == FAVORITES) {
        return browser->view == HISTORY ? browser->history.urls[index] : browser->favorites.urls[index];
    }
    static const char *const menu[] = {"Open URL", "Search", "Read current page", "Previous page", "Reload",
                                      "Page links", "History", "Favorites", "Add favorite", "Search results"};
    if (index == TOGGLE_FAVORITE && browser->current && url_index(&browser->favorites, browser->current->document.address) >= 0) {
        return "Remove favorite";
    }
    return menu[index];
}

static void draw_results(void)
{
    const web_search_results_t *results = &browser->search->results;
    const web_search_result_t *item = &results->items[browser->selected_result];
    char position[24];
    snprintf(position, sizeof(position), "%u/%u", browser->selected_result + 1, results->count);
    ui_line(192, 4, 40, position, UI_MUTED, UI_BG);
    const char *cursor = item->title;
    for (unsigned i = 0; i < 2; ++i) {
        ESP_ERROR_CHECK(display_ui_line(8, 28 + 16 * i, WIDTH, &cursor, UI_TEXT, UI_BG));
    }
    cursor = item->snippet;
    for (unsigned i = 0; i < 3; ++i) {
        ESP_ERROR_CHECK(display_ui_line(8, 65 + 16 * i, WIDTH, &cursor, UI_MUTED, UI_BG));
    }
    const char *host = strstr(item->url, "://") + 3;
    char domain[39];
    size_t length = strcspn(host, "/?");
    snprintf(domain, sizeof(domain), "%.*s", (int)(length < sizeof(domain) ? length : sizeof(domain) - 1), host);
    line(117, browser->notice[0] ? browser->notice : domain, UI_ACCENT, UI_BG);
}

static void draw(void *context, bool new_page)
{
    static view_t drawn_view;
    if (!browser) {
        ui_clear();
        ui_title("Web");
        line(35, "Out of memory", UI_ACCENT, UI_BG);
        return;
    }
    receive_page();
    static const char *const titles[] = {"Web", "Open URL", "Search", "Loading", "Page", "Page links",
                                        "History", "Favorites", "Search results", "Unsent drafts"};
    view_t mode = browser->view;
    bool changed = new_page || mode != drawn_view;
    drawn_view = mode;
    if (changed) {
        ui_clear();
    }
    const char *title = titles[mode];
    if (mode == PAGE && browser->current->document.title[0]) {
        title = browser->current->document.title;
    } else if (mode == PAGE && browser->current->document.image.pixels) {
        title = "Image";
    }
    if (changed && mode == PAGE) {
        line(4, title, UI_TEXT, UI_BG);
    } else if (changed) {
        ui_title(title);
    }
    if (mode == ADDRESS || mode == SEARCH) {
#if CONFIG_TINYPC_NETWORK_TESTS
        if (mode == SEARCH) {
            unsigned query = atomic_exchange(&test_query, 0);
            if (query) {
                bool loaded = text_editor_set(&browser->editors[1], test_queries[query - 1]);
                ESP_LOGI("web", "SEARCH_PREFILL_%s", loaded ? "PASS" : "FAIL");
            }
        }
#endif
        text_editor_draw(&browser->editors[mode == SEARCH], false, browser->notice[0] ? browser->notice : NULL);
        return;
    }
    if (mode == RESULTS) {
        draw_results();
        return;
    }
    if (mode == PAGE) {
        const web_document_t *document = &browser->current->document;
        const web_image_t *image = &document->image;
        if (image->pixels) {
            int x = (BOARD_LCD_WIDTH - image->width) / 2;
            int y = UI_HEADER + (110 - image->height) / 2;
            ESP_ERROR_CHECK(display_image(x, y, image->width, image->height, image->pixels));
        } else {
            const char *text = document->body + browser->offset;
            if (!*text) {
                text = "No readable text";
            }
            unsigned rows_to_draw = document->clipped || browser->notice[0] ? PAGE_ROWS - 1 : PAGE_ROWS;
            for (unsigned row = 0; row < rows_to_draw; ++row) {
                ESP_ERROR_CHECK(display_ui_line(8, 26 + row * 16, WIDTH, &text, UI_TEXT, UI_BG));
            }
            if (document->clipped && !browser->notice[0]) {
                line(117, "Page excerpt", UI_MUTED, UI_BG);
            }
        }
    } else if (mode != LOADING) {
        unsigned count = rows();
        unsigned visible = browser->notice[0] ? MENU_ROWS - 1 : MENU_ROWS;
        unsigned start = (browser->selected / visible) * visible;
        ESP_ERROR_CHECK(display_fill(UI_MARGIN, 106, WIDTH, 29, UI_BG));
        for (unsigned i = 0; i < visible; ++i) {
            ui_row(UI_MARGIN, 27 + i * 20, WIDTH, 19, start + i < count ? item(start + i) : NULL,
                   start + i < count && start + i == browser->selected);
        }
        if (!count) {
            line(29, "No entries", UI_MUTED, UI_BG);
        }
    }
    if (browser->notice[0]) {
        const char *notice = browser->notice;
        int y = mode == PAGE ? 117 : 106;
        ESP_ERROR_CHECK(display_utf8_line(8, y, WIDTH, &notice, UI_ACCENT, UI_BG));
        if (mode != PAGE && *notice) {
            ESP_ERROR_CHECK(display_utf8_line(8, 118, WIDTH, &notice, UI_ACCENT, UI_BG));
        }
    }
}

static void favorite(void)
{
    const char *address = browser->current->document.address;
    int index = url_index(&browser->favorites, address);
    if (index < 0 && browser->favorites.count == LIST_LIMIT) {
        strcpy(browser->notice, "Favorites is full");
        return;
    }
    urls_t updated = browser->favorites;
    if (index >= 0) {
        remove_url(&updated, (unsigned)index);
    } else {
        push(&updated, address, true);
    }
    if (storage_replace(favorites_name, &updated, sizeof(updated)) == ESP_OK) {
        browser->favorites = updated;
        strcpy(browser->notice, index >= 0 ? "Favorite removed" : "Favorite saved");
    } else {
        strcpy(browser->notice, "Favorites could not be saved");
    }
}

static void choose(void)
{
    unsigned selection = browser->selected;
    if (browser->view == LINKS) {
        const web_document_t *document = &browser->current->document;
        char address[WEB_URL_LIMIT + 1];
        const char *href = selection < document->link_count ? document->links[selection].href :
                           document->images[selection - document->link_count].href;
        if (web_resolve(document->address, href, address)) {
            begin(address, NEW_PAGE);
        } else {
            strcpy(browser->notice, "Link type unsupported");
        }
        return;
    }
    if (browser->view == HISTORY || browser->view == FAVORITES) {
        const urls_t *list = browser->view == HISTORY ? &browser->history : &browser->favorites;
        begin(list->urls[selection], NEW_PAGE);
        return;
    }
    switch ((item_t)selection) {
    case OPEN_URL:
    case FIND_ON_WEB:
        view(selection == OPEN_URL ? ADDRESS : SEARCH);
        break;
    case SHOW_RESULTS:
        if (browser->search) {
            view(RESULTS);
        } else {
            strcpy(browser->notice, "No search results");
        }
        break;
    case GO_BACK:
        if (browser->back.count) {
            begin(browser->back.urls[0], BACK_PAGE);
        } else {
            strcpy(browser->notice, "No previous page");
        }
        break;
    case SHOW_HISTORY:
        view(HISTORY);
        break;
    case SHOW_FAVORITES:
        view(FAVORITES);
        break;
    default:
        if (!browser->current) {
            strcpy(browser->notice, "Open a page first");
        } else if (selection == RELOAD) {
            begin(browser->current->document.address, CURRENT_PAGE);
        } else if (selection == TOGGLE_FAVORITE) {
            favorite();
        } else {
            view(selection == READ ? PAGE : LINKS);
        }
        break;
    }
}

static app_action_t edit(button_event_t event)
{
    bool query = browser->view == SEARCH;
    text_editor_t *editor = &browser->editors[query];
    text_input_action_t result = text_editor_handle(editor, event);
    if (result == TEXT_INPUT_BACK) {
        browser->draft_pending[query] = editor->length != 0;
        view(MENU);
        return APP_REDRAW_PAGE;
    }
    if (result == TEXT_INPUT_FINISH) {
        char address[WEB_URL_LIMIT + 1];
        bool valid = query ? web_search_url(editor->text, address) : web_resolve(NULL, editor->text, address);
        if (valid) {
            begin(address, query ? SEARCH_REQUEST : NEW_PAGE);
            if (browser->view == LOADING) {
                browser->draft_pending[query] = false;
            }
        } else {
            strcpy(browser->notice, "Check the URL or search text");
        }
    } else if (result == TEXT_INPUT_FULL) {
        strcpy(browser->notice, "Text is full");
    } else if (result == TEXT_INPUT_REDRAW) {
        browser->notice[0] = '\0';
    }
    return result == TEXT_INPUT_KEEP ? APP_KEEP : APP_REDRAW;
}

static void scroll(bool down)
{
    const char *body = browser->current->document.body;
    const char *current = body + browser->offset;
    if (down) {
        const char *next = display_ui_next_line(current, WIDTH);
        if (*next) {
            browser->offset = next - body;
        }
        return;
    }
    for (const char *start = body; start < current;) {
        const char *next = display_ui_next_line(start, WIDTH);
        if (next >= current || next <= start) {
            browser->offset = start - body;
            break;
        }
        start = next;
    }
}

static app_action_t input(void *context, button_event_t event)
{
    bool back = event == BUTTON_EVENT_BOTH_TAP || event == BUTTON_EVENT_BOTH_HOLD;
    bool select = event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD;
    bool move = event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_RIGHT_TAP;
    if (!browser) {
        return back ? APP_CLOSE : APP_KEEP;
    }
    view_t mode = browser->view;
    if (mode == ADDRESS || mode == SEARCH) {
        return edit(event);
    }
    if (back) {
        if (mode == MENU) {
            if (browser->draft_pending[0] || browser->draft_pending[1]) {
                view(DISCARD_DRAFTS);
                return APP_REDRAW_PAGE;
            }
            return APP_CLOSE;
        }
        if (mode == LOADING) {
            cancel_fetch();
            view(browser->loading_from);
        } else {
            view(mode == LINKS ? PAGE : mode == PAGE && browser->from_search ? RESULTS : MENU);
        }
        return APP_REDRAW_PAGE;
    }
    if (mode == LOADING || (!move && !select)) {
        return APP_KEEP;
    }
    if (mode == DISCARD_DRAFTS) {
        if (move) {
            browser->selected ^= 1;
        } else if (browser->selected == 1) {
            return APP_CLOSE;
        } else {
            view(MENU);
        }
    } else if (mode == RESULTS) {
        const web_search_results_t *results = &browser->search->results;
        unsigned count = results->count;
        if (move) {
            browser->selected_result = (browser->selected_result + (event == BUTTON_EVENT_LEFT_TAP ? 1 : count - 1)) % count;
            browser->notice[0] = '\0';
        } else {
            begin(results->items[browser->selected_result].url, RESULT_TARGET);
        }
    } else if (mode == PAGE) {
        if (browser->current->document.image.pixels) {
            return APP_KEEP;
        }
        if (move) {
            scroll(event == BUTTON_EVENT_LEFT_TAP);
        } else {
            view(LINKS);
        }
    } else {
        unsigned count = rows();
        if (!count) {
            return APP_KEEP;
        }
        if (move) {
            browser->selected = (browser->selected + (event == BUTTON_EVENT_LEFT_TAP ? 1 : count - 1)) % count;
        } else {
            choose();
        }
    }
    return APP_REDRAW;
}

const app_t web_app = {.name = "Web", .open = open_browser, .close = close_browser, .input = input, .draw = draw, .button_lifecycle = true};
