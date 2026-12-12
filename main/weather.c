#include "weather.h"

#include "weather_api.h"
#include "button_events.h"
#include "display.h"
#include "esp_log.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "storage.h"
#include "system_clock.h"
#include "text_editor.h"
#include "ui.h"
#include "wifi_service.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(x) (sizeof(x) / sizeof((x)[0]))
enum { CURRENT, HOURLY, WEEKLY, LOCATIONS, REFRESH, MENU, SEARCH, RESULTS };
enum { IDLE, FETCH, LOOKUP };
enum { TTL = 1800, CACHE_VERSION = 1 };
static const char *const menu[] = {"Current Weather", "Hourly Forecast", "Weekly Forecast",
                                  "Change Location", "Refresh"};
static const struct { const char *en, *ko; int32_t lat, lon; } cities[] = {
    {"Seoul","서울",375665,1269780}, {"Busan","부산",351796,1290756},
    {"Incheon","인천",374565,1267052}, {"Daegu","대구",358714,1286014},
    {"Daejeon","대전",363504,1273845}, {"Gwangju","광주",351597,1268526},
    {"Ulsan","울산",355388,1293114}, {"Sejong","세종",364800,1272890},
    {"Suwon","수원",372639,1270286}, {"Chuncheon","춘천",378815,1277298},
    {"Gangneung","강릉",377516,1288761}, {"Cheongju","청주",366425,1274890},
    {"Jeonju","전주",358245,1271480}, {"Changwon","창원",352282,1286811},
    {"Pohang","포항",360192,1293435}, {"Jeju","제주",334999,1265312},
};

typedef struct {
    uint32_t crc, version;
    wx_city_t selected;
    wx_forecast_t forecast;
} cache_t;

typedef struct {
    unsigned kind;
    atomic_bool cancel;
    SemaphoreHandle_t finished;
    bool korean;
    int result;
    wx_city_t city;
    char query[WX_QUERY+1];
    union { wx_forecast_t forecast; wx_city_t matches[WX_RESULTS]; };
} job_t;

typedef struct {
    cache_t cache;
    job_t job;
    wx_city_t matches[WX_RESULTS];
    text_editor_t editor;
    unsigned page, row, offset, count;
    int64_t retry;
    bool online, clock, failed, unsaved, dirty;
    const char *notice;
} weather_t;

static weather_t *w;
static const char file[] = "weather.v1";
static bool ko(void) { return ui_language() == UI_KOREAN; }

static const char *city_name(const wx_city_t *city)
{
    for (unsigned i = 0; i < COUNT(cities); i++)
        if (cities[i].lat == city->lat && cities[i].lon == city->lon)
            return ko() ? cities[i].ko : cities[i].en;
    return city->name;
}

static wx_city_t builtin(unsigned i)
{
    wx_city_t city = {.lat = cities[i].lat, .lon = cities[i].lon, .country = "KR"};
    snprintf(city.name, sizeof city.name, "%s", cities[i].en);
    return city;
}

static uint32_t checksum(const cache_t *cache)
{
    return esp_rom_crc32_le(0, (const uint8_t *)&cache->version, sizeof *cache - sizeof cache->crc);
}

static void save(void)
{
    w->cache.crc = checksum(&w->cache);
    w->unsaved = storage_replace(file, &w->cache, sizeof w->cache) != ESP_OK;
}

static bool matches_location(void)
{
    const wx_city_t *a = &w->cache.selected, *b = &w->cache.forecast.city;
    return a->lat == b->lat && a->lon == b->lon;
}

static bool due(time_t now)
{
    int64_t saved = w->cache.forecast.updated;
    return !saved || !matches_location() || now < saved || now - saved >= TTL;
}

static void worker(void *arg)
{
    job_t *job = arg;
    if (job->kind == FETCH)
        job->result = wx_fetch(&job->city, &job->forecast, &job->cancel) ? 1 : -1;
    else
        job->result = wx_search(job->query, job->korean, job->matches, &job->cancel);
    ESP_LOGI("weather", "request=%u result=%d stack=%u", job->kind, job->result,
             (unsigned)uxTaskGetStackHighWaterMark(NULL));
    xSemaphoreGive(job->finished);
    button_events_notify_app();
    vTaskDelete(NULL);
}

static void cancel_job(void)
{
    if (!w->job.kind) return;
    atomic_store(&w->job.cancel, true);
    xSemaphoreTake(w->job.finished, portMAX_DELAY);
    w->job.kind = IDLE;
}

static bool start_job(unsigned kind)
{
    job_t *j = &w->job;
    if (j->kind) return false;
    if (!w->online || !w->clock) {
        w->notice = w->online ? "Time sync" : "Offline";
        return false;
    }
    j->kind = kind;
    j->city = w->cache.selected;
    j->korean = ko();
    if (kind == LOOKUP) strcpy(j->query, w->editor.text);
    atomic_store(&j->cancel, false);
    if (!j->finished || xTaskCreate(worker, "weather", 9216, j, 1, NULL) != pdPASS) {
        j->kind = IDLE;
        w->notice = "Low memory";
        w->retry = esp_timer_get_time() + 60000000;
        return false;
    }
    w->notice = NULL;
    return true;
}

static void navigate(unsigned page)
{
    w->page = page;
    w->row = w->offset = 0;
    w->notice = NULL;
    w->dirty = true;
}

bool weather_poll(void)
{
    if (!w) return false;
    struct tm local;
    bool online = wifi_service_status() == WIFI_STATUS_CONNECTED;
    bool clock_set = system_clock_local(&local);
    bool changed = online != w->online || clock_set != w->clock;
    if (changed) {
        w->online = online;
        w->clock = clock_set;
        w->retry = 0;
        w->notice = NULL;
    }
    job_t *j = &w->job;
    if (j->kind && xSemaphoreTake(j->finished, 0)) {
        unsigned kind = j->kind;
        j->kind = IDLE;
        if (kind == LOOKUP) {
            w->count = j->result > 0 ? j->result : 0;
            if (w->count) {
                memcpy(w->matches, j->matches, w->count * sizeof(wx_city_t));
                navigate(RESULTS);
            } else w->notice = j->result ? "Search failed" : "No results";
        } else {
            w->failed = j->result != 1;
            if (!w->failed) {
                if (!w->cache.forecast.updated) w->dirty = true;
                w->cache.forecast = j->forecast;
                save();
                w->retry = 0;
                ESP_LOGI("weather", "cached=%d hours=%u days=%u temp=%d code=%u bytes=%u stamp=%lld",
                         !w->unsaved, WX_HOURS, WX_DAYS, j->forecast.temperature,
                         j->forecast.code, (unsigned)sizeof w->cache, (long long)j->forecast.updated);
            } else w->retry = esp_timer_get_time() + 60000000;
        }
        changed = true;
    }
    if (!j->kind && online && clock_set && w->retry <= esp_timer_get_time() && due(time(NULL))) {
        start_job(FETCH);
        changed = true;
    }
    return changed;
}

static void open_weather(void *ctx)
{
    w = calloc(1, sizeof *w);
    if (!w) return;
    size_t bytes;
    cache_t *c = &w->cache;
    if (storage_read(file, c, sizeof *c, &bytes) != ESP_OK || bytes != sizeof *c ||
        c->version != CACHE_VERSION || c->crc != checksum(c)) {
        memset(c, 0, sizeof *c);
        c->version = CACHE_VERSION;
        c->selected = builtin(0);
    } else {
        ESP_LOGI("weather", "restore match=%d stamp=%lld", matches_location(), (long long)c->forecast.updated);
    }
    w->job.finished = xSemaphoreCreateBinary();
    text_editor_start_ascii(&w->editor, WX_QUERY);
    weather_poll();
}

static void close_weather(void *ctx)
{
    if (!w) return;
    cancel_job();
    if (w->job.finished) vSemaphoreDelete(w->job.finished);
    free(w);
    w = NULL;
}

static void select_city(wx_city_t city)
{
    cancel_job();
    w->cache.selected = city;
    // Keep the previous forecast, labelled with its own city, until success.
    save();
    w->failed = false;
    w->retry = 0;
    navigate(CURRENT);
    weather_poll();
}

static app_action_t input_weather(void *ctx, button_event_t event)
{
    if (!w) return APP_CLOSE;
    bool back = event == BUTTON_EVENT_BOTH_TAP;
    bool hold = event == BUTTON_EVENT_LEFT_HOLD || event == BUTTON_EVENT_RIGHT_HOLD;
    bool tap = event == BUTTON_EVENT_LEFT_TAP || event == BUTTON_EVENT_RIGHT_TAP;
    bool next = event == BUTTON_EVENT_LEFT_TAP;
    if (w->page == SEARCH) {
        if (w->job.kind == LOOKUP) {
            if (!back && event != BUTTON_EVENT_BOTH_HOLD) return APP_KEEP;
            cancel_job();
            return APP_REDRAW;
        }
        text_input_action_t action = text_editor_handle(&w->editor, event);
        if (action == TEXT_INPUT_KEEP) return APP_KEEP;
        w->notice = NULL;
        if (action == TEXT_INPUT_BACK) navigate(LOCATIONS);
        else if (action == TEXT_INPUT_FULL) w->notice = "City name is full";
        else if (action == TEXT_INPUT_FINISH) {
            if (strspn(w->editor.text, " ") == w->editor.length) w->notice = "Enter a city";
            else {
                cancel_job();
                start_job(LOOKUP);
            }
        }
        return APP_REDRAW;
    }
    if (event == BUTTON_EVENT_BOTH_HOLD) return APP_CLOSE;
    if (!hold && !tap && !back) return APP_KEEP;
    if (back) {
        if (w->page == CURRENT) return APP_CLOSE;
        unsigned origin = w->page;
        navigate(origin == MENU ? CURRENT : origin == RESULTS ? SEARCH : MENU);
        if (w->page == MENU) w->row = origin;
    } else if (w->page == CURRENT) {
        navigate(MENU);
    } else if (w->page == HOURLY || w->page == WEEKLY) {
        if (hold) {
            unsigned old = w->page;
            navigate(MENU);
            w->row = old;
        } else {
            unsigned pages = w->page == HOURLY ? 6 : 2;
            w->offset = (w->offset + (next ? 1 : pages-1)) % pages;
        }
    } else if (tap) {
        unsigned count = w->page == MENU ? COUNT(menu) : w->page == RESULTS ? w->count : COUNT(cities)+1;
        w->row = (w->row + (next ? 1 : count-1)) % count;
    } else if (w->page == MENU) {
        unsigned choice = w->row;
        navigate(choice == REFRESH ? CURRENT : choice);
        if (choice == REFRESH && !w->job.kind) start_job(FETCH);
    } else if (w->page == RESULTS) select_city(w->matches[w->row]);
    else if (w->row) select_city(builtin(w->row-1));
    else navigate(SEARCH);
    return APP_REDRAW;
}

enum { SKY, PART, CLOUD, FOG, DRIZZLE, RAIN, SNOW, STORM };
static unsigned condition(int code)
{
    if (code <= 1) return SKY;
    if (code == 2) return PART;
    if (code == 3) return CLOUD;
    if (code <= 48) return FOG;
    if (code < 60) return DRIZZLE;
    if ((code >= 71 && code <= 77) || code == 85 || code == 86) return SNOW;
    return code >= 95 ? STORM : RAIN;
}
static const char *const descriptions[] = {"Clear", "Some clouds", "Cloudy", "Fog", "Drizzle",
                                            "Rain", "Snow", "Thunderstorm"};
enum { HOT = 0xfba9, COLD = 0x659f, SUN = 0xff06, WHITE = 0xe73e };

typedef struct { unsigned type; bool night; int zoom, x, y; } icon_t;
static uint16_t pixel(const icon_t *i, int x, int y)
{
    static const uint16_t cloud[] = {0x03c0,0x07e0,0x0ff0,0x3ffc,0x7ffe,0x7ffe,0x3ffc};
    static const uint16_t bolt[] = {0x01c0,0x0380,0x07f0,0x00e0,0x01c0,0x0300};
    unsigned k = i->type;
    if (k != SKY) {
        int row = y - (k == CLOUD ? 5 : 3);
        if (row >= 0 && row < 7 && (cloud[row] & (1u << x)))
            return row > 4 ? 0x96da : k == STORM ? 0x8c96 : WHITE;
        if (y >= 10) {
            if (k == STORM && (bolt[y-10] & (1u << x))) return SUN;
            if (k == FOG && (y == 11 || y == 14) && x > 1 && x < 14) return 0xadb7;
            if (k == SNOW && (x == 4 || x == 11) && (y >= 11 && y <= 15)) return WHITE;
            if (k == SNOW && y == 13 && ((x >= 2 && x <= 6) || (x >= 9 && x <= 13))) return WHITE;
            if ((k == RAIN || k == DRIZZLE) && x >= 2 && x <= 13 &&
                (x + y/2) % 4 == 0 && (k == RAIN || y % 3 == 0)) return COLD;
        }
    }
    if (k == SKY || k == PART) {
        int a = x - (k == PART ? 5 : 8), b = y - (k == PART ? 4 : 8);
        int r = a*a + b*b;
        if (i->night) return r <= 32 && (a-3)*(a-3)+(b+2)*(b+2)>24 ? WHITE : UI_BG;
        if (r < 18) return r < 10 ? SUN : 0xfd85;
        if (r > 26 && r < 53 && (!a || !b || abs(a) == abs(b))) return SUN;
    }
    return UI_BG;
}

static void icon_row(void *ctx, int x, int y, int width, uint16_t *line)
{
    icon_t *i = ctx;
    for (int n = 0; n < width; n++) line[n] = pixel(i, (x+n-i->x)/i->zoom, (y-i->y)/i->zoom);
}

static void icon(int x, int y, int code, int zoom, bool night)
{
    icon_t i = {condition(code), night, zoom, x, y};
    ESP_ERROR_CHECK(display_draw_rows(x, y, 16*zoom, 16*zoom, icon_row, &i));
}

enum { TEMP_X = 34, TEMP_Y = 22 };
static void temperature_row(void *ctx, int x, int y, int width, uint16_t *line)
{
    static const uint8_t digits[][7] = {
        {14,17,17,17,17,17,14}, {4,12,4,4,4,4,14}, {14,17,1,2,4,8,31},
        {30,1,1,14,1,1,30}, {2,6,10,18,31,2,2}, {31,16,16,30,1,1,30},
        {14,16,16,30,17,17,14}, {31,1,2,4,8,8,8}, {14,17,17,14,17,17,14},
        {14,17,17,15,1,1,14}, {0,0,0,31,0,0,0}
    };
    const char *s = ctx;
    int left = (4 - (int)strlen(s))*12;
    for (int i = 0; i < width; i++) {
        int pos = x+i-TEMP_X;
        line[i] = UI_BG;
        if (pos < left || pos >= 96-left) continue;
        int col = (pos-left)/4;
        char c = s[col/6];
        int glyph = c == '-' ? 10 : c-'0';
        if (digits[glyph][(y-TEMP_Y)/4] & (16 >> (col%6))) line[i] = UI_TEXT;
    }
}

static void small(int x, int y, const char *s, uint16_t color)
{
    ESP_ERROR_CHECK(display_text(x, y, s, color, UI_BG));
}

static const char *status(void)
{
    if (!w->online) return "Offline";
    if (!w->clock) return "Time sync";
    if (w->job.kind == FETCH) return "Updating";
    if (w->unsaved) return "Save error";
    if (w->failed) return "Failed";
    return w->notice ? w->notice : "";
}

static void footer(void)
{
    small(4, 121, "Open-Meteo.com", UI_MUTED);
    bool stale = !w->online || w->failed || !w->clock || due(time(NULL));
    if (stale && w->cache.forecast.updated) ui_line(93, 117, 53, ui_tr("Stale"), HOT, UI_BG);
    else ESP_ERROR_CHECK(display_fill(93, 117, 53, 16, UI_BG));
    ui_line(147, 117, 91, ui_tr(status()), stale ? HOT : UI_ACCENT, UI_BG);
}

static void probability(char out[6], uint8_t p)
{
    if (p > 100) strcpy(out, "--");
    else snprintf(out, 6, "%u%%", p);
}

static void draw_current(void)
{
    const wx_forecast_t *f = &w->cache.forecast;
    const wx_city_t *city = f->updated ? &f->city : &w->cache.selected;
    char s[64], pop[6];
    ui_line(4, 0, 140, city_name(city), UI_TEXT, UI_BG);
    if (!f->updated) {
        ui_line(8, 49, 224, ui_tr(w->job.kind ? "Updating" : "No forecast"), UI_MUTED, UI_BG);
        footer();
        return;
    }
    snprintf(s, sizeof s, "%02u/%02u %02u:%02u", f->days[0].month, f->days[0].day, f->hour, f->minute);
    ui_line(148, 0, 90, s, UI_MUTED, UI_BG);
    icon(2, 20, f->code, 2, !f->daylight);
    snprintf(s, sizeof s, "%d", f->temperature);
    ESP_ERROR_CHECK(display_draw_rows(TEMP_X, TEMP_Y, 104, 28, temperature_row, s));
    small(82+strlen(s)*12, 22, "C", UI_TEXT);
    ui_line(141, 19, 98, ui_tr(descriptions[condition(f->code)]), UI_ACCENT, UI_BG);
    snprintf(s, sizeof s, ko() ? "체감 %dC" : "Feels %dC", f->feels);
    ui_line(141, 37, 98, s, UI_TEXT, UI_BG);
    probability(pop, f->hours[0].pop);
    snprintf(s, sizeof s, ko() ? "습도%u%% %ukm/h 강수%s" : "RH %u%% %ukm/h Rain %s", f->humidity, f->wind, pop);
    const char *cursor = s;
    ESP_ERROR_CHECK(display_utf8_line(4, 55, 169, &cursor, UI_TEXT, UI_BG));
    snprintf(s, sizeof s, "%4d", f->days[0].high);
    small(177, 59, s, HOT);
    snprintf(s, sizeof s, "%4d", f->days[0].low);
    small(208, 59, s, COLD);
    ESP_ERROR_CHECK(display_fill(4, 73, 232, 1, UI_PANEL));
    for (int i = 0; i < 5; ++i) {
        const wx_day_t *d = &f->days[i];
        int x = 48*i;
        snprintf(s, sizeof s, "%02u/%02u", d->month, d->day);
        small(x+9, 77, s, UI_MUTED);
        icon(x+16, 87, d->code, 1, false);
        snprintf(s, sizeof s, "%3d", d->high);
        small(x+2, 106, s, HOT);
        snprintf(s, sizeof s, "%3d", d->low);
        small(x+25, 106, s, COLD);
    }
    footer();
}

static void draw_forecast(void)
{
    const wx_forecast_t *f = &w->cache.forecast;
    bool daily = w->page == WEEKLY;
    char s[64], pop[6];
    ui_line(4, 1, 178, ui_tr(menu[w->page]), UI_ACCENT, UI_BG);
    snprintf(s, sizeof s, "%u/%u", w->offset+1, daily ? 2 : 6);
    ui_line(195, 1, 44, s, UI_MUTED, UI_BG);
    if (!f->updated) {
        ui_line(8, 50, 224, ui_tr("No forecast"), UI_MUTED, UI_BG);
    } else for (unsigned i = 0; i < 4; i++) {
        unsigned index = 4*w->offset + i;
        int y = 22 + 23*i;
        if (daily && index >= WX_DAYS) {
            ESP_ERROR_CHECK(display_fill(0, y, 240, 19, UI_BG));
            continue;
        }
        const wx_hour_t *h = &f->hours[index];
        const wx_day_t *d = daily ? &f->days[index] : NULL;
        if (d) snprintf(s, sizeof s, "%02u/%02u", d->month, d->day);
        else snprintf(s, sizeof s, "%02u:%02u", h->hour, h->minute);
        ui_line(3, y, 45, s, UI_TEXT, UI_BG);
        icon(52, y, d ? d->code : h->code, 1, false);
        snprintf(s, sizeof s, "%dC", d ? d->high : h->value);
        ui_line(77, y, 47, s, d ? HOT : UI_TEXT, UI_BG);
        if (d) snprintf(s, sizeof s, "%dC", d->low);
        else strcpy(s, "");
        ui_line(125, y, 49, s, COLD, UI_BG);
        probability(pop, d ? d->pop : h->pop);
        ui_line(187, y, 48, pop, UI_ACCENT, UI_BG);
    }
    footer();
}

static void draw_list(void)
{
    unsigned count = w->page == MENU ? COUNT(menu) : w->page == RESULTS ? w->count : COUNT(cities)+1;
    unsigned first = w->row/5*5;
    ui_line(7, 2, 137, ui_tr(w->page == LOCATIONS ? "Change Location" :
                          w->page == RESULTS ? "Search results" : "Weather"), UI_ACCENT, UI_BG);
    if (w->page == RESULTS) small(158, 6, "GeoNames.org", UI_MUTED);
    else ui_line(145, 2, 90, city_name(&w->cache.selected), UI_MUTED, UI_BG);
    for (unsigned i = 0; i < 5; ++i) {
        unsigned n = first+i;
        const char *label = NULL;
        char place[112];
        if (n < count) {
            if (w->page == MENU) label = ui_tr(menu[n]);
            else if (w->page == LOCATIONS) {
                label = n ? (ko() ? cities[n-1].ko : cities[n-1].en) : ui_tr("Search city");
            } else {
                const wx_city_t *c = &w->matches[n];
                snprintf(place, sizeof place, "%s  %s  %s", c->country, c->name, c->region);
                label = place;
            }
        }
        ui_row(6, 23 + i*22, 228, 21, label, n == w->row);
    }
}

static void draw_weather(void *ctx, bool page)
{
    if (!w) {
        ui_clear();
        ui_line(8, 51, 224, ui_tr("Low memory"), UI_TEXT, UI_BG);
        return;
    }
    if (page || w->dirty) {
        ui_clear();
        w->dirty = false;
    }
    if (w->page == CURRENT) draw_current();
    else if (w->page == HOURLY || w->page == WEEKLY) draw_forecast();
    else if (w->page == SEARCH) {
        ui_title("Search city");
        text_editor_draw(&w->editor, false, ui_tr(w->job.kind == LOOKUP ? "Searching" : w->notice));
    } else draw_list();
}

const app_t weather_app = {.name = "Weather", .open = open_weather, .close = close_weather,
                           .input = input_weather, .draw = draw_weather,
                           .button_lifecycle = true, .private_input = true};

#ifdef CONFIG_TINYPC_WEATHER_TEST
#include "weather_test.inc"
#endif
