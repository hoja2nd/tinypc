#include "web_app.h"

#include <ctype.h>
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
#include "web_catalog.h"
#include "web_fetch.h"

enum { WIDTH = BOARD_LCD_WIDTH - 16, MENU_ROWS = 5, BACK_LIMIT = 4, SCROLL_HISTORY = 32,
       LINE_BYTES = WIDTH / 8 * 4 + 1, BODY_WINDOW = 768 };
typedef enum { MENU, SEARCH, COMPLETIONS, PRESETS, EDIT_PRESETS, EDIT_SITE, SITE_NAME, SITE_URL, MOVE_SITE,
               DELETE_SITE, LOADING, PAGE, PAGE_ACTIONS, LINKS, RESULTS, DISCARD_DRAFT, SITE_HOME, SITE_SEARCH } view_t;
typedef enum { OPEN_PAGE, FOLLOW_LINK, BACK_PAGE, RELOAD_PAGE, SEARCH_REQUEST, RESULT_TARGET, READ_PORTAL } navigation_t;
typedef enum { ADD_SITE, RENAME_SITE, CHANGE_URL, SAVE_PAGE } edit_t;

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
    web_recent_t visited;
    web_recent_t queries;
    web_presets_t presets;
    struct {
        char url[WEB_URL_LIMIT + 1];
        size_t offset;
    } back[BACK_LIMIT];
    unsigned back_count;
    fetch_job_t *current;
    fetch_job_t *search;
    text_editor_t search_input;
    text_editor_t site_input;
    text_editor_t portal_input;
    char portal_address[WEB_URL_LIMIT + 1];
    web_site_t portal;
    web_preset_t draft_site;
    edit_t edit;
    bool draft_pending;
    bool site_pending;
    bool portal_pending;
    bool presets_writable;
    bool reading;
    view_t view;
    view_t loading_from;
    view_t page_origin;
    view_t portal_origin;
    view_t results_origin;
    unsigned selected;
    unsigned selected_result;
    unsigned site_index;
    unsigned draft_index;
    size_t offset;
    size_t scroll_history[SCROLL_HISTORY];
    unsigned scroll_count;
    char notice[64];
#if CONFIG_TINYPC_NETWORK_TESTS
    bool test_flow;
#endif
} browser_t;

#if CONFIG_TINYPC_NETWORK_TESTS
static const char *const test_queries[] = {"ESP32", "Minecraft", "Wikipedia"};
static atomic_uint test_query;
static atomic_bool flow_requested;
static atomic_bool flow_done;

bool web_app_test_queue_flow(void)
{
    atomic_store(&flow_done, false);
    atomic_store(&flow_requested, true);
    return button_events_notify_app();
}

bool web_app_test_take_flow(void)
{
    return atomic_exchange(&flow_requested, false);
}

void web_app_test_finish_flow(void)
{
    atomic_store(&flow_done, true);
}

bool web_app_test_flow_done(void)
{
    return atomic_load(&flow_done);
}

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
#endif
static browser_t *browser;
static fetch_job_t *running;
static fetch_job_t *finished;
static portMUX_TYPE job_lock = portMUX_INITIALIZER_UNLOCKED;

static bool remember(web_recent_t *history, const char *item, bool query)
{
#if CONFIG_TINYPC_NETWORK_TESTS
    if (browser->test_flow) {
        return true;
    }
#endif
    return web_recent_record(history, item, query) == ESP_OK;
}

static void release_job(fetch_job_t *job)
{
    if (job) {
        if (job->action != SEARCH_REQUEST) {
            web_document_reset(&job->document);
        }
        free(job);
    }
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

static bool begin(const char *address, navigation_t action)
{
    portENTER_CRITICAL(&job_lock);
    bool busy = running || finished;
    portEXIT_CRITICAL(&job_lock);
    if (busy) {
        strcpy(browser->notice, "Previous request is closing");
        return false;
    }
    fetch_job_t *job = calloc(1, sizeof(*job));
    if (!job) {
        strcpy(browser->notice, "Out of memory");
        return false;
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
        return false;
    }
    browser->loading_from = browser->view;
    view(LOADING);
    return true;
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
        view(browser->loading_from == COMPLETIONS ? SEARCH : browser->loading_from);
        strcpy(browser->notice, job->error);
        release_job(job);
        return;
    }
    if (job->action == SEARCH_REQUEST) {
        browser->results_origin = browser->loading_from == SITE_SEARCH ? SITE_SEARCH : SEARCH;
        if (browser->loading_from == SITE_SEARCH) {
            browser->portal_pending = false;
        } else {
            browser->draft_pending = false;
        }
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
    size_t offset = 0;
    if (job->action == BACK_PAGE) {
        offset = browser->back[--browser->back_count].offset;
    } else if (job->action == RELOAD_PAGE) {
        offset = browser->offset;
    } else if (job->action == FOLLOW_LINK && browser->current) {
        unsigned index = browser->back_count;
        if (index == BACK_LIMIT) {
            memmove(browser->back, browser->back + 1, (BACK_LIMIT - 1) * sizeof(browser->back[0]));
            --index;
        } else {
            ++browser->back_count;
        }
        strcpy(browser->back[index].url, browser->current->document.address);
        browser->back[index].offset = browser->offset;
    } else {
        browser->back_count = 0;
        browser->page_origin = browser->loading_from == COMPLETIONS ? SEARCH : browser->loading_from;
        if (browser->page_origin == SEARCH) {
            browser->draft_pending = false;
        } else if (browser->page_origin == SITE_SEARCH) {
            browser->portal_pending = false;
        }
    }
    release_job(browser->current);
    browser->current = job;
    browser->offset = offset < job->document.text_size ? offset : 0;
    browser->scroll_count = 0;
    web_site_t portal = job->action == OPEN_PAGE && browser->loading_from != SITE_SEARCH ?
                        web_search_site(job->document.address) : WEB_SITE_NONE;
    if (portal == WEB_SITE_NONE) {
        view(PAGE);
    } else {
        browser->portal = portal;
        browser->portal_origin = browser->page_origin;
        strcpy(browser->portal_address, job->document.address);
        view(SITE_HOME);
    }
#if CONFIG_TINYPC_NETWORK_TESTS
    if (job->action == RESULT_TARGET) {
        ESP_LOGI("web", "SEARCH_TARGET_VIEW text=%u image=%d",
                 (unsigned)job->document.text_size, job->document.image.pixels != NULL);
    }
#endif
    if (!remember(&browser->visited, job->document.address, false)) {
        strcpy(browser->notice, "Address could not be saved");
    }
}

static void open_browser(void *context)
{
    browser = calloc(1, sizeof(*browser));
    if (browser) {
        text_editor_start_ascii(&browser->search_input, TEXT_EDITOR_LIMIT);
        text_editor_start_ascii(&browser->portal_input, TEXT_EDITOR_LIMIT);
        web_recent_load(&browser->visited, false);
        web_recent_load(&browser->queries, true);
        browser->presets_writable = web_presets_load(&browser->presets) == ESP_OK;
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

static unsigned completions(web_completion_t items[WEB_COMPLETION_LIMIT])
{
    return web_complete(&browser->presets, &browser->visited, &browser->queries, browser->search_input.text, items);
}

static unsigned rows(void)
{
    switch (browser->view) {
    case MENU: case DELETE_SITE: case DISCARD_DRAFT: case SITE_HOME: return 2;
    case PRESETS: case EDIT_PRESETS: return browser->presets.count + 1;
    case MOVE_SITE: return browser->presets.count;
    case EDIT_SITE: case PAGE_ACTIONS: return 4;
    case COMPLETIONS: {
        web_completion_t items[WEB_COMPLETION_LIMIT];
        return 1 + completions(items);
    }
    case LINKS:
        return browser->current->document.link_count + browser->current->document.image_count;
    default: return 0;
    }
}

static unsigned move_preview(unsigned index)
{
    unsigned from = browser->site_index, to = browser->selected;
    if (index == to) {
        return from;
    }
    if (from < to && index >= from && index < to) {
        return index + 1;
    }
    return from > to && index > to && index <= from ? index - 1 : index;
}

static const char *portal_title(void)
{
    return browser->portal == WEB_SITE_WIKIPEDIA ? "Wikipedia" : "DuckDuckGo Lite";
}

static const char *portal_search_label(void)
{
    return browser->portal == WEB_SITE_WIKIPEDIA ? "Search Wikipedia" : "Search DuckDuckGo";
}

static const char *item(unsigned index)
{
    static const char *const menu[] = {"Search", "Presets"};
    static const char *const edits[] = {"Rename", "Edit URL", "Move", "Delete"};
    static const char *const actions[] = {"Page links", "Reading view", "Refresh", "Save to Presets"};
    switch (browser->view) {
    case MENU: return menu[index];
    case SITE_HOME: return index == 0 ? portal_search_label() : "Read page";
    case EDIT_SITE: return edits[index];
    case PAGE_ACTIONS: return index == 1 && browser->reading ? "Show page title" : actions[index];
    case DELETE_SITE: return index == 0 ? "Keep site" : "Delete site";
    case DISCARD_DRAFT: return index == 0 ? "Keep draft" : "Discard draft";
    case PRESETS:
        return index == browser->presets.count ? "Edit" : browser->presets.entries[index].name;
    case EDIT_PRESETS:
        return index == 0 ? "Add site" : browser->presets.entries[index - 1].name;
    case MOVE_SITE:
        return browser->presets.entries[move_preview(index)].name;
    case COMPLETIONS: {
        if (index == 0) {
            char url[WEB_URL_LIMIT + 1];
            web_input_t kind = web_classify_input(browser->search_input.text, url);
            return kind == WEB_INPUT_ADDRESS ? "Open typed address" :
                   kind == WEB_INPUT_SEARCH ? "Search typed words" : "Continue typing";
        }
        web_completion_t items[WEB_COMPLETION_LIMIT];
        unsigned count = completions(items);
        return index <= count ? items[index - 1].label : NULL;
    }
    case LINKS: {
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
    default:
        return NULL;
    }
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
    line(117, browser->notice[0] ? ui_tr(browser->notice) : domain, UI_ACCENT, UI_BG);
}

static unsigned page_lines(void)
{
    return browser->reading ? 7 : 6;
}

static const char *next_body_line(const char *start, const char **visible_end)
{
    const char *end = display_ui_next_line(start, WIDTH);
    if (end > start && isalnum((unsigned char)end[-1]) && isalnum((unsigned char)*end)) {
        const char *word = end;
        while (word > start && (unsigned char)word[-1] < 128 && word[-1] != ' ') {
            --word;
        }
        if (word > start) {
            end = word;
        }
    }
    if (visible_end) {
        const char *last = end;
        while (last > start && (last[-1] == ' ' || last[-1] == '\n')) {
            --last;
        }
        *visible_end = last;
    }
    while (*end == ' ') {
        ++end;
    }
    return end;
}

typedef struct {
    const web_document_t *doc;
    size_t offset;
    size_t origin;
    size_t size;
    char buffer[BODY_WINDOW];
} body_cursor_t;

static bool body_line(body_cursor_t *cursor, char visible[LINE_BYTES], bool *heading)
{
    if (cursor->offset >= cursor->doc->text_size) {
        return false;
    }
    size_t position = cursor->offset - cursor->origin;
    if (!cursor->size || position + LINE_BYTES >= cursor->size) {
        cursor->origin = cursor->offset;
        cursor->size = web_body_read(cursor->doc, cursor->offset, cursor->buffer, sizeof(cursor->buffer));
        position = 0;
    }
    if (position >= cursor->size) {
        return false;
    }
    const char *start = cursor->buffer + position;
    bool title = *start == WEB_HEADING;
    start += title;
    const char *end;
    const char *next = next_body_line(start, &end);
    cursor->offset += next - start + title;
    if (visible) {
        memcpy(visible, start, end - start);
        visible[end - start] = '\0';
        *heading = title;
    }
    return next > start || title;
}

static void draw_page(void)
{
    const web_document_t *document = &browser->current->document;
    const web_image_t *image = &document->image;
    if (image->pixels) {
        int x = (BOARD_LCD_WIDTH - image->width) / 2;
        int y = UI_HEADER + (110 - image->height) / 2;
        ESP_ERROR_CHECK(display_image(x, y, image->width, image->height, image->pixels));
        return;
    }
    body_cursor_t cursor = {.doc = document, .offset = browser->offset};
    int top = browser->reading ? 3 : 23;
    for (unsigned row = 0; row < page_lines(); ++row) {
        char visible[LINE_BYTES] = {0};
        bool heading = false;
        body_line(&cursor, visible, &heading);
        line(top + row * 16, visible, heading ? UI_ACCENT : UI_TEXT, UI_BG);
    }
    ESP_ERROR_CHECK(display_fill(UI_MARGIN, 119, WIDTH, 16, UI_BG));
    if (browser->notice[0] || (document->clipped && cursor.offset >= document->text_size)) {
        line(119, ui_tr(browser->notice[0] ? browser->notice : "Page excerpt"), UI_MUTED, UI_BG);
    } else if (document->text_size) {
        unsigned fill = WIDTH * cursor.offset / document->text_size;
        ESP_ERROR_CHECK(display_fill(UI_MARGIN, 128, WIDTH, 2, UI_PANEL));
        if (fill) {
            ESP_ERROR_CHECK(display_fill(UI_MARGIN, 128, fill, 2, UI_ACCENT));
        }
    }
}

static void draw(void *context, bool new_page)
{
    static view_t drawn_view;
    static bool drawn_reading;
    if (!browser) {
        ui_clear();
        ui_title("Web");
        line(35, "Out of memory", UI_ACCENT, UI_BG);
        return;
    }
    receive_page();
    static const char *const titles[] = {"Web", "Search", "Suggestions", "Presets", "Edit presets", "Edit site",
                                        "Site name", "Site URL", "Move site", "Delete site", "Loading", "Page",
                                        "Page actions", "Page links", "Search results", "Unsent search", "", ""};
    view_t mode = browser->view;
    bool changed = new_page || mode != drawn_view || (mode == PAGE && browser->reading != drawn_reading);
    drawn_view = mode;
    drawn_reading = browser->reading;
    if (changed) {
        ui_clear();
        if (mode != PAGE) {
            ui_title(mode == SITE_HOME ? portal_title() : mode == SITE_SEARCH ? portal_search_label() : titles[mode]);
        } else if (!browser->reading || browser->current->document.image.pixels) {
            const web_document_t *doc = &browser->current->document;
            line(4, doc->title[0] ? doc->title : ui_tr(doc->image.pixels ? "Image" : "Page"), UI_TEXT, UI_BG);
        }
    }
    if (mode == SEARCH || mode == SITE_NAME || mode == SITE_URL || mode == SITE_SEARCH) {
        const char *notice = browser->notice[0] ? ui_tr(browser->notice) : NULL;
        if (mode == SEARCH) {
#if CONFIG_TINYPC_NETWORK_TESTS
            unsigned query = atomic_exchange(&test_query, 0);
            if (query) {
                bool loaded = text_editor_set(&browser->search_input, test_queries[query - 1]);
                ESP_LOGI("web", "SEARCH_PREFILL_%s", loaded ? "PASS" : "FAIL");
            }
#endif
            web_completion_t items[WEB_COMPLETION_LIMIT];
            if (!notice && !browser->search_input.delete_on_release && completions(items)) {
                notice = items[0].label;
            }
        }
        text_editor_t *editor = mode == SEARCH ? &browser->search_input :
                                mode == SITE_SEARCH ? &browser->portal_input : &browser->site_input;
        text_editor_draw(editor, false, notice);
        return;
    }
    if (mode == RESULTS) {
        draw_results();
        return;
    }
    if (mode == PAGE) {
        draw_page();
        return;
    }
    if (mode != LOADING) {
        unsigned count = rows();
        unsigned visible = browser->notice[0] ? MENU_ROWS - 1 : MENU_ROWS;
        unsigned start = (browser->selected / visible) * visible;
        ESP_ERROR_CHECK(display_fill(UI_MARGIN, 106, WIDTH, 29, UI_BG));
        for (unsigned row = 0; row < visible; ++row) {
            unsigned index = start + row;
            const char *label = index < count ? item(index) : NULL;
            bool data = (mode == PRESETS && index < browser->presets.count) || (mode == EDIT_PRESETS && index > 0) ||
                        mode == MOVE_SITE || mode == LINKS || (mode == COMPLETIONS && index > 0);
            ui_row(UI_MARGIN, 27 + row * 20, WIDTH, 19, data ? label : ui_tr(label),
                   index < count && index == browser->selected);
        }
        if (!count) {
            line(29, ui_tr("No entries"), UI_MUTED, UI_BG);
        }
    }
    if (browser->notice[0]) {
        const char *notice = ui_tr(browser->notice);
        ESP_ERROR_CHECK(display_utf8_line(8, 106, WIDTH, &notice, UI_ACCENT, UI_BG));
        if (*notice) {
            ESP_ERROR_CHECK(display_utf8_line(8, 118, WIDTH, &notice, UI_ACCENT, UI_BG));
        }
    }
}

static void start_site_input(view_t next, const char *text)
{
    text_editor_start_ascii(&browser->site_input, next == SITE_NAME ? WEB_PRESET_NAME : WEB_URL_LIMIT);
    text_editor_set(&browser->site_input, text);
    view(next);
}

static void start_site_edit(edit_t edit)
{
    if (!browser->presets_writable) {
        strcpy(browser->notice, "Preset storage unavailable");
        return;
    }
    if ((edit == ADD_SITE || edit == SAVE_PAGE) && browser->presets.count == WEB_PRESET_LIMIT) {
        strcpy(browser->notice, "Presets is full");
        return;
    }
    bool resume = browser->site_pending && browser->edit == edit &&
                  (edit == ADD_SITE || (edit == SAVE_PAGE && browser->current &&
                   !strcmp(browser->draft_site.url, browser->current->document.address)) ||
                   ((edit == RENAME_SITE || edit == CHANGE_URL) && browser->site_index == browser->draft_index));
    browser->edit = edit;
    browser->draft_index = browser->site_index;
    if (resume) {
        bool rename = edit != CHANGE_URL;
        start_site_input(rename ? SITE_NAME : SITE_URL, rename ? browser->draft_site.name : browser->draft_site.url);
        return;
    }
    browser->site_pending = false;
    if (edit == ADD_SITE || edit == SAVE_PAGE) {
        browser->draft_site = (web_preset_t){0};
        if (edit == SAVE_PAGE) {
            const web_document_t *doc = &browser->current->document;
            strcpy(browser->draft_site.url, doc->address);
            const char *name = doc->title[0] ? doc->title : strstr(doc->address, "://") + 3;
            // Keep the entire name in UTF-8 when the title exceeds the editor limit.
            size_t size = doc->title[0] ? strlen(name) : strcspn(name, "/?");
            if (size > WEB_PRESET_NAME) {
                size = WEB_PRESET_NAME;
                while (size && ((unsigned char)name[size] & 0xc0) == 0x80) {
                    --size;
                }
            }
            memcpy(browser->draft_site.name, name, size);
        }
    } else {
        browser->draft_site = browser->presets.entries[browser->site_index];
    }
    bool name = edit != CHANGE_URL;
    start_site_input(name ? SITE_NAME : SITE_URL, name ? browser->draft_site.name : browser->draft_site.url);
}

static bool save_presets(web_presets_t *edited, view_t target)
{
    bool saved = browser->presets_writable && web_presets_save(edited) == ESP_OK;
    if (saved) {
        browser->presets = *edited;
        view(target);
    } else {
        strcpy(browser->notice, "Presets could not be saved");
    }
    free(edited);
    return saved;
}

static web_presets_t *copy_presets(void)
{
    web_presets_t *edited = malloc(sizeof(*edited));
    if (edited) {
        *edited = browser->presets;
    } else {
        strcpy(browser->notice, "Out of memory");
    }
    return edited;
}

static void save_site(void)
{
    web_presets_t *edited = copy_presets();
    if (!edited) {
        return;
    }
    bool adding = browser->edit == ADD_SITE || browser->edit == SAVE_PAGE;
    unsigned index = adding ? edited->count++ : browser->site_index;
    edited->entries[index] = browser->draft_site;
    if (save_presets(edited, browser->edit == SAVE_PAGE ? PAGE : EDIT_PRESETS) &&
        browser->view == EDIT_PRESETS) {
        browser->selected = index + 1;
    }
    if (browser->view != SITE_NAME && browser->view != SITE_URL) {
        browser->site_pending = false;
    }
}

static void change_order_or_delete(void)
{
    web_presets_t *edited = copy_presets();
    if (!edited) {
        return;
    }
    unsigned from = browser->site_index, to = browser->selected;
    bool deleting = browser->view == DELETE_SITE;
    if (deleting) {
        --edited->count;
        memmove(edited->entries + from, edited->entries + from + 1, (edited->count - from) * sizeof(edited->entries[0]));
        memset(edited->entries + edited->count, 0, sizeof(edited->entries[0]));
    } else if (from != to) {
        for (unsigned index = 0; index < edited->count; ++index) {
            edited->entries[index] = browser->presets.entries[move_preview(index)];
        }
    }
    if (save_presets(edited, EDIT_PRESETS) && browser->site_pending &&
        (browser->edit == RENAME_SITE || browser->edit == CHANGE_URL)) {
        unsigned index = browser->draft_index;
        if (deleting && index == from) {
            browser->site_pending = false;
        } else if (deleting && index > from) {
            --browser->draft_index;
        } else if (!deleting && index == from) {
            browser->draft_index = to;
        } else if (!deleting && from < index && index <= to) {
            --browser->draft_index;
        } else if (!deleting && to <= index && index < from) {
            ++browser->draft_index;
        }
    }
}

static void submit_search(const char *input, bool forced_address)
{
    char address[WEB_URL_LIMIT + 1];
    web_input_t kind = web_classify_input(input, address);
    if (forced_address) {
        kind = web_resolve(NULL, input, address) ? WEB_INPUT_ADDRESS : WEB_INPUT_INVALID;
    }
    if (kind == WEB_INPUT_INVALID) {
        strcpy(browser->notice, "Check the address or search");
    } else if (begin(address, kind == WEB_INPUT_ADDRESS ? OPEN_PAGE : SEARCH_REQUEST) && kind == WEB_INPUT_SEARCH) {
        web_recent_record(&browser->queries, input, true);
    }
}

static void choose(void)
{
    unsigned selection = browser->selected;
    switch (browser->view) {
    case MENU:
        view(selection == 0 ? SEARCH : PRESETS);
        break;
    case SITE_HOME:
        if (selection == 0) {
            view(SITE_SEARCH);
        } else if (browser->current && !strcmp(browser->current->document.address, browser->portal_address)) {
            browser->page_origin = SITE_HOME;
            browser->offset = 0;
            view(PAGE);
        } else {
            begin(browser->portal_address, READ_PORTAL);
        }
        break;
    case COMPLETIONS: {
        if (selection == 0) {
            if (browser->search_input.length) {
                submit_search(browser->search_input.text, false);
            } else {
                view(SEARCH);
            }
            break;
        }
        web_completion_t items[WEB_COMPLETION_LIMIT];
        if (selection <= completions(items)) {
            web_completion_t picked = items[selection - 1];
            // A previous query remains a query even if its text resembles a URL.
            if (!picked.address) {
                char address[WEB_URL_LIMIT + 1];
                if (web_search_url(picked.input, address) && begin(address, SEARCH_REQUEST)) {
                    text_editor_set(&browser->search_input, picked.input);
                    web_recent_record(&browser->queries, picked.input, true);
                }
            } else {
                text_editor_set(&browser->search_input, picked.input);
                submit_search(picked.input, true);
            }
        }
        break;
    }
    case PRESETS:
        if (selection < browser->presets.count) {
            const char *url = browser->presets.entries[selection].url;
            if (web_search_site(url) == WEB_SITE_WIKIPEDIA) {
                browser->portal = WEB_SITE_WIKIPEDIA;
                browser->portal_origin = PRESETS;
                view(SITE_SEARCH);
            } else {
                begin(url, OPEN_PAGE);
            }
        } else {
            view(EDIT_PRESETS);
            if (!browser->presets_writable) {
                strcpy(browser->notice, "Preset storage unavailable");
            }
        }
        break;
    case EDIT_PRESETS:
        if (selection == 0) {
            start_site_edit(ADD_SITE);
        } else {
            browser->site_index = selection - 1;
            view(EDIT_SITE);
        }
        break;
    case EDIT_SITE:
        if (!browser->presets_writable) {
            strcpy(browser->notice, "Preset storage unavailable");
        } else if (selection < 2) {
            start_site_edit(selection == 0 ? RENAME_SITE : CHANGE_URL);
        } else if (selection == 2) {
            view(MOVE_SITE);
            browser->selected = browser->site_index;
        } else {
            view(DELETE_SITE);
        }
        break;
    case MOVE_SITE:
        change_order_or_delete();
        break;
    case DELETE_SITE:
        if (selection == 0) {
            view(EDIT_SITE);
        } else {
            change_order_or_delete();
        }
        break;
    case PAGE_ACTIONS:
        if (selection == 0) {
            view(LINKS);
        } else if (selection == 1) {
            browser->reading = !browser->reading;
            browser->scroll_count = 0;
            view(PAGE);
        } else if (selection == 2) {
            begin(browser->current->document.address, RELOAD_PAGE);
        } else {
            start_site_edit(SAVE_PAGE);
        }
        break;
    case LINKS: {
        const web_document_t *doc = &browser->current->document;
        const char *href = selection < doc->link_count ? doc->links[selection].href :
                           doc->images[selection - doc->link_count].href;
        char address[WEB_URL_LIMIT + 1];
        if (web_resolve(doc->address, href, address)) {
            begin(address, FOLLOW_LINK);
        } else {
            strcpy(browser->notice, "Link type unsupported");
        }
        break;
    }
    default:
        break;
    }
}

static app_action_t edit(button_event_t event)
{
    view_t mode = browser->view;
    text_editor_t *editor = mode == SEARCH ? &browser->search_input :
                            mode == SITE_SEARCH ? &browser->portal_input : &browser->site_input;
    text_input_action_t action = text_editor_handle(editor, event);
    if (action == TEXT_INPUT_BACK) {
        if (mode == SEARCH) {
            browser->draft_pending = editor->length != 0;
            view(MENU);
        } else if (mode == SITE_SEARCH) {
            browser->portal_pending = editor->length != 0;
            view(browser->portal_origin == PRESETS && browser->portal == WEB_SITE_WIKIPEDIA ? PRESETS : SITE_HOME);
        } else {
            strcpy(mode == SITE_URL ? browser->draft_site.url : browser->draft_site.name, editor->text);
            browser->site_pending = true;
            if (mode == SITE_URL && browser->edit == ADD_SITE) {
                start_site_input(SITE_NAME, browser->draft_site.name);
            } else {
                view(browser->edit == SAVE_PAGE ? PAGE_ACTIONS : browser->edit == ADD_SITE ? EDIT_PRESETS : EDIT_SITE);
            }
        }
        return APP_REDRAW_PAGE;
    }
    if (action == TEXT_INPUT_FINISH) {
        if (mode == SEARCH) {
            web_completion_t items[WEB_COMPLETION_LIMIT];
            if (completions(items)) {
                view(COMPLETIONS);
            } else {
                submit_search(editor->text, false);
            }
        } else if (mode == SITE_SEARCH) {
            char address[WEB_URL_LIMIT + 1];
            if (!web_site_search_url(browser->portal, editor->text, address)) {
                strcpy(browser->notice, "Check the search text");
            } else if (begin(address, SEARCH_REQUEST)) {
                remember(&browser->queries, editor->text, true);
            }
        } else if (mode == SITE_NAME) {
            if (!editor->length || strspn(editor->text, " ") == editor->length) {
                strcpy(browser->notice, "Enter a site name");
            } else {
                strcpy(browser->draft_site.name, editor->text);
                if (browser->edit == ADD_SITE) {
                    start_site_input(SITE_URL, browser->draft_site.url);
                } else {
                    save_site();
                }
            }
        } else if (web_classify_input(editor->text, browser->draft_site.url) == WEB_INPUT_ADDRESS) {
            save_site();
        } else {
            browser->draft_site.url[0] = '\0';
            strcpy(browser->notice, "Use a URL, domain or IP");
        }
    } else if (action == TEXT_INPUT_FULL) {
        strcpy(browser->notice, "Text is full");
    } else if (action == TEXT_INPUT_REDRAW) {
        browser->notice[0] = '\0';
    }
    return action == TEXT_INPUT_KEEP ? APP_KEEP : APP_REDRAW;
}

static void scroll(bool down)
{
    body_cursor_t cursor = {.doc = &browser->current->document, .offset = browser->offset};
    unsigned step = page_lines() - 1;
    if (down) {
        for (unsigned i = 0; i < step && body_line(&cursor, NULL, NULL); ++i) {}
        size_t next = cursor.offset;
        if (body_line(&cursor, NULL, NULL) && cursor.offset < cursor.doc->text_size) {
            if (browser->scroll_count == SCROLL_HISTORY) {
                memmove(browser->scroll_history, browser->scroll_history + 1,
                        (SCROLL_HISTORY - 1) * sizeof(browser->scroll_history[0]));
                --browser->scroll_count;
            }
            browser->scroll_history[browser->scroll_count++] = browser->offset;
            browser->offset = next;
        }
    } else if (browser->scroll_count) {
        browser->offset = browser->scroll_history[--browser->scroll_count];
    } else {
        size_t previous[7] = {0};
        unsigned read = 0;
        cursor.offset = 0;
        while (cursor.offset < browser->offset) {
            size_t start = cursor.offset;
            if (!body_line(&cursor, NULL, NULL)) {
                break;
            }
            previous[read++ % step] = start;
        }
        browser->offset = read < step ? 0 : previous[(read - step) % step];
    }
}

static app_action_t back(void)
{
    switch (browser->view) {
    case MENU:
        if (!browser->draft_pending && !browser->site_pending && !browser->portal_pending) {
            return APP_CLOSE;
        }
        view(DISCARD_DRAFT);
        break;
    case LOADING: {
        view_t from = browser->loading_from;
        cancel_fetch();
        view(from);
        break;
    }
    case PAGE:
        if (browser->back_count) {
            begin(browser->back[browser->back_count - 1].url, BACK_PAGE);
        } else {
            view(browser->page_origin);
        }
        break;
    case LINKS: case PAGE_ACTIONS: view(PAGE); break;
    case COMPLETIONS: view(SEARCH); break;
    case RESULTS: view(browser->results_origin); break;
    case SITE_HOME: view(browser->portal_origin); break;
    case EDIT_PRESETS: view(PRESETS); break;
    case EDIT_SITE: case MOVE_SITE: view(EDIT_PRESETS); break;
    case DELETE_SITE: view(EDIT_SITE); break;
    default: view(MENU); break;
    }
    return APP_REDRAW_PAGE;
}

static app_action_t input(void *context, button_event_t event)
{
    bool go_back = event == BUTTON_EVENT_BOTH_TAP || event == BUTTON_EVENT_BOTH_HOLD;
    bool select = event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD;
    bool move = event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_RIGHT_TAP;
    if (!browser) {
        return go_back ? APP_CLOSE : APP_KEEP;
    }
    view_t mode = browser->view;
    if (mode == SEARCH || mode == SITE_NAME || mode == SITE_URL || mode == SITE_SEARCH) {
        return edit(event);
    }
    if (go_back) {
        return back();
    }
    if (mode == LOADING || (!move && !select)) {
        return APP_KEEP;
    }
    if (mode == DISCARD_DRAFT && select) {
        if (browser->selected == 1) {
            return APP_CLOSE;
        }
        if (browser->draft_pending) {
            view(SEARCH);
        } else if (browser->portal_pending) {
            view(SITE_SEARCH);
        } else {
            browser->site_index = browser->draft_index;
            start_site_edit(browser->edit);
        }
    } else if (mode == RESULTS) {
        const web_search_results_t *results = &browser->search->results;
        if (move) {
            unsigned count = results->count;
            browser->selected_result = (browser->selected_result + (event == BUTTON_EVENT_LEFT_TAP ? 1 : count - 1)) % count;
            browser->notice[0] = '\0';
        } else {
            begin(results->items[browser->selected_result].url, RESULT_TARGET);
        }
    } else if (mode == PAGE) {
        if (select) {
            view(PAGE_ACTIONS);
        } else if (!browser->current->document.image.pixels) {
            scroll(event == BUTTON_EVENT_LEFT_TAP);
        }
    } else {
        unsigned count = rows();
        if (!count) {
            return APP_KEEP;
        }
        if (move) {
            browser->selected = (browser->selected + (event == BUTTON_EVENT_LEFT_TAP ? 1 : count - 1)) % count;
            browser->notice[0] = '\0';
        } else {
            choose();
        }
    }
    return APP_REDRAW;
}

const app_t web_app = {.name = "Web", .open = open_browser, .close = close_browser, .input = input, .draw = draw, .button_lifecycle = true};

#if CONFIG_TINYPC_NETWORK_TESTS
#include <assert.h>

void web_app_test_start_flow(void)
{
    assert(browser);
    browser->test_flow = true;
    browser->presets.count = 1;
    strcpy(browser->presets.entries[0].name, "Wikipedia");
    strcpy(browser->presets.entries[0].url, "https://www.wikipedia.org/");
    input(NULL, BUTTON_EVENT_LEFT_TAP);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    assert(browser->view == SITE_SEARCH && !running && text_editor_set(&browser->portal_input, "서울"));
    input(NULL, BUTTON_EVENT_PRESS);
    input(NULL, BUTTON_EVENT_LEFT_EXTENDED);
    input(NULL, BUTTON_EVENT_RELEASE);
}

bool web_app_test_step_flow(void)
{
    if (!browser || !browser->test_flow || browser->view == LOADING) {
        return false;
    }
    if (browser->view == RESULTS && !browser->notice[0]) {
        assert(browser->search->results.count > 1);
        input(NULL, BUTTON_EVENT_LEFT_TAP);
        input(NULL, BUTTON_EVENT_RIGHT_TAP);
        input(NULL, BUTTON_EVENT_LEFT_HOLD);
        draw(NULL, true);
        return false;
    }
    if (browser->view == PAGE) {
        assert(browser->current->document.text_size && strstr(browser->current->document.title, "서울"));
        input(NULL, BUTTON_EVENT_LEFT_TAP);
        draw(NULL, false);
        input(NULL, BUTTON_EVENT_BOTH_TAP);
        assert(browser->view == RESULTS);
        input(NULL, BUTTON_EVENT_BOTH_TAP);
        assert(browser->view == SITE_SEARCH);
        input(NULL, BUTTON_EVENT_BOTH_TAP);
        assert(browser->view == PRESETS);
        input(NULL, BUTTON_EVENT_BOTH_TAP);
        assert(browser->view == MENU);
        ESP_LOGI("web-test", "WIKIPEDIA_PRESET_SELECT_AND_BACK_PASS");
    } else {
        ESP_LOGW("web-test", "WIKIPEDIA_FLOW_FAILED view=%d %s", browser->view, browser->notice);
        view(MENU);
    }
    browser->portal_pending = false;
    return true;
}

static void submit_fixture_text(const char *text)
{
    assert(text_editor_set(&browser->site_input, text));
    input(NULL, BUTTON_EVENT_PRESS);
    input(NULL, BUTTON_EVENT_LEFT_EXTENDED);
    input(NULL, BUTTON_EVENT_RELEASE);
}

void web_app_test_menu(void)
{
    open_browser(NULL);
    assert(browser && rows() == 2 && !strcmp(item(0), "Search") && !strcmp(item(1), "Presets"));
    web_presets_t *original = malloc(sizeof(*original));
    assert(original);
    *original = browser->presets;
    memset(&browser->presets, 0, sizeof(browser->presets));
    browser->presets.count = 1;
    strcpy(browser->presets.entries[0].name, "Example");
    strcpy(browser->presets.entries[0].url, "https://example.com/");
    input(NULL, BUTTON_EVENT_LEFT_TAP);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    assert(browser->view == PRESETS && !strcmp(item(rows() - 1), "Edit"));
    draw(NULL, true);
    input(NULL, BUTTON_EVENT_RIGHT_TAP);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    assert(browser->view == SITE_NAME);
    submit_fixture_text("Test site");
    assert(browser->view == SITE_URL);
    submit_fixture_text("192.0.2.9");
    assert(browser->view == EDIT_PRESETS && browser->presets.count == 2);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    submit_fixture_text("Renamed site");
    assert(!strcmp(browser->presets.entries[1].name, "Renamed site"));
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    input(NULL, BUTTON_EVENT_LEFT_TAP);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    submit_fixture_text("example.org");
    assert(!strcmp(browser->presets.entries[1].url, "https://example.org"));
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    input(NULL, BUTTON_EVENT_LEFT_TAP);
    input(NULL, BUTTON_EVENT_LEFT_TAP);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    assert(browser->view == MOVE_SITE);
    input(NULL, BUTTON_EVENT_RIGHT_TAP);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    assert(browser->view == EDIT_PRESETS && !strcmp(browser->presets.entries[0].name, "Renamed site"));
    input(NULL, BUTTON_EVENT_LEFT_TAP);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    input(NULL, BUTTON_EVENT_RIGHT_TAP);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    assert(browser->view == DELETE_SITE);
    input(NULL, BUTTON_EVENT_LEFT_TAP);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    assert(browser->view == EDIT_PRESETS && browser->presets.count == 1 &&
           !strcmp(browser->presets.entries[0].name, "Example"));
    strcpy(browser->presets.entries[0].url, "https://www.wikipedia.org/");
    view(PRESETS);
    input(NULL, BUTTON_EVENT_LEFT_HOLD);
    assert(browser->view == SITE_SEARCH && !running && text_editor_set(&browser->portal_input, "ESP32"));
    input(NULL, BUTTON_EVENT_BOTH_TAP);
    assert(browser->view == PRESETS && !strcmp(browser->portal_input.text, "ESP32"));
    const char sentence[] = "This first short line ends comfortably before wrapping.";
    const char *visible_end;
    const char *next = next_body_line(sentence, &visible_end);
    assert(next > sentence && next[-1] == ' ' && *next != ' ' && visible_end == next - 1);

    fetch_job_t *fixture = calloc(1, sizeof(*fixture));
    html_reader_t *reader = calloc(1, sizeof(*reader));
    assert(fixture && reader);
    html_reader_init(reader, &fixture->document);
    static const char paragraph[] = "<p>서울 LCD scroll test crosses from RAM into LittleFS.</p>";
    for (unsigned i = 0; i < 240; ++i) {
        html_reader_read(reader, paragraph, sizeof(paragraph) - 1, false);
    }
    html_reader_finish(reader);
    free(reader);
    assert(fixture->document.cache_slot);
    browser->current = fixture;
    view(PAGE);
    for (unsigned i = 0; i < 40 && browser->offset < WEB_BODY_RAM; ++i) {
        scroll(true);
    }
    assert(browser->offset >= WEB_BODY_RAM);
    size_t after = browser->offset;
    draw(NULL, true);
    scroll(false);
    assert(browser->offset < after);
    scroll(true);
    assert(browser->offset == after);
    ESP_LOGI("web-test", "PAGED_BODY_LCD_AND_REVERSE_PASS");
    ESP_LOGI("web-test", "SITE_SEARCH_ENTRY_AND_WORD_WRAP_PASS");
    ESP_ERROR_CHECK(web_presets_save(original));
    free(original);
    close_browser(NULL);
    ESP_LOGI("web-test", "TWO_ROW_MENU_AND_PRESET_EDITS_PASS");
}
#endif

#ifdef CONFIG_TINYPC_WEATHER_TEST
#include "weather_test.h"
void test_web_inputs(void)
{
    open_browser(NULL);
    assert(browser);
    view(SEARCH);
    test_input_screen(&web_app, &browser->search_input, false);
    view(SITE_SEARCH);
    test_input_screen(&web_app, &browser->portal_input, false);
    start_site_input(SITE_NAME, "");
    test_input_screen(&web_app, &browser->site_input, false);
    start_site_input(SITE_URL, "");
    test_input_screen(&web_app, &browser->site_input, false);
    close_browser(NULL);
}
#endif
