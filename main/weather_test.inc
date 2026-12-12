// Included only in the opt-in hardware test build. No credentials or messages are submitted.
#include "weather_test.h"
#include "esp_heap_caps.h"

static const button_event_t dot = BUTTON_EVENT_LEFT_TAP, dash = BUTTON_EVENT_RIGHT_TAP;
static const button_event_t confirm = BUTTON_EVENT_LEFT_HOLD, erase = BUTTON_EVENT_RIGHT_HOLD;
static const button_event_t both = BUTTON_EVENT_BOTH_TAP, options = BUTTON_EVENT_BOTH_HOLD;

void test_input_screen(const app_t *app, text_editor_t *editor, bool masked)
{
    bool morse = text_input_method() == INPUT_MORSE;
    assert(editor->morse == morse);
    if (morse) {
        app->input(NULL, dot);
        text_editor_draw(editor, masked, NULL);
        app->input(NULL, dash);
        app->input(NULL, confirm);
    } else {
        for (int i = 0; i < 5; ++i) app->input(NULL, dot);
    }
    char result[8];
    text_editor_preview(editor, masked, result, sizeof result);
    assert(!strcmp(editor->text, "a") && !strcmp(result, masked ? "*" : "a"));
    text_editor_draw(editor, masked, NULL);
    if (morse) {
        app->input(NULL, options);
        app->input(NULL, dash);
        assert(editor->mode_choice == MORSE_BACK);
        app->input(NULL, confirm);
    } else app->input(NULL, both);
}

static text_input_action_t choose(text_editor_t *e, morse_item_t item)
{
    text_editor_handle(e, options);
    for (unsigned i = 0; i < item; ++i) text_editor_handle(e, dot);
    text_editor_draw(e, false, NULL);
    return text_editor_handle(e, confirm);
}

static void test_code(void)
{
    text_editor_t e;
    text_editor_start_ascii(&e, 5);
    text_editor_handle(&e, dot);
    vTaskDelay(pdMS_TO_TICKS(1600));
    assert(!e.length && !strcmp(e.code, "."));
    text_editor_handle(&e, both);
    assert(e.morse_notice == MORSE_PENDING && !e.length);
    assert(choose(&e, MORSE_SUBMIT) == TEXT_INPUT_REDRAW && e.morse_notice == MORSE_PENDING);
    choose(&e, MORSE_CONTINUE);
    choose(&e, MORSE_CASE);
    text_editor_handle(&e, dash);
    text_editor_handle(&e, confirm);
    text_editor_handle(&e, both);
    for (int i = 0; i < 6; i++) text_editor_handle(&e, dot);
    text_editor_handle(&e, confirm);
    assert(e.morse_notice == MORSE_INVALID && !strcmp(e.code, "......"));
    text_editor_handle(&e, erase);
    text_editor_handle(&e, confirm);
    for (const char *p = ".--.-."; *p; ++p) text_editor_handle(&e, *p == '.' ? dot : dash);
    text_editor_handle(&e, confirm);
    choose(&e, MORSE_SYMBOLS);
    text_editor_handle(&e, dot);
    text_editor_handle(&e, dot);
    text_editor_draw(&e, false, NULL);
    text_editor_handle(&e, confirm);
    assert(!strcmp(e.text, "A 5@#") && text_editor_handle(&e, both) == TEXT_INPUT_FULL);
    text_editor_handle(&e, erase);
    assert(!strcmp(e.text, "A 5@") && choose(&e, MORSE_SUBMIT) == TEXT_INPUT_FINISH);
    assert(choose(&e, MORSE_BACK) == TEXT_INPUT_BACK);
    for (char c = '!'; c <= '~'; c++) {
        const char *code = morse_encode(c);
        if (!code) assert(strchr(text_ascii_symbols, c));
        else assert(morse_decode(code, c >= 'A' && c <= 'Z') == c);
    }
    char candidates[56];
    assert(morse_candidates(".-", false, candidates, sizeof candidates) > 1);
    assert(strchr(candidates, 'a') && strchr(candidates, '@') && !strchr(candidates, 'b'));
    text_editor_start_ascii(&e, 64);
    for (int i = 0; i < 64; i++) {
        text_editor_handle(&e, dot);
        text_editor_handle(&e, dash);
        text_editor_handle(&e, confirm);
    }
    assert(strspn(e.text, "a") == 64);
    ESP_LOGI("wx-test", "MORSE_PASS");
}

static bool connected(void)
{
    struct tm tm;
    for (int i = 0; i < 250; ++i) {
        if (wifi_service_status() == WIFI_STATUS_CONNECTED && system_clock_local(&tm)) return true;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    return false;
}

static bool settle(void)
{
    for (int i = 0; w->job.kind && i < 500; ++i) {
        vTaskDelay(pdMS_TO_TICKS(50));
        weather_poll();
    }
    draw_weather(NULL, false);
    return !w->job.kind && !w->failed && !w->unsaved && !w->notice;
}

static void measure(const char *tag)
{
    unsigned cap = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    size_t total, available;
    ESP_ERROR_CHECK(storage_space(&total, &available));
    ESP_LOGI("wx-test", "%s heap=%u min=%u largest=%u used=%u total=%u", tag,
             heap_caps_get_free_size(cap), heap_caps_get_minimum_free_size(cap),
             heap_caps_get_largest_free_block(cap), total-available, total);
}

static bool test_forecast(void)
{
    if (!connected()) return false;
    measure("before");
    open_weather(NULL);
    assert(w);
    wx_city_t original = w->cache.selected;
    if (!w->job.kind) start_job(FETCH);
    draw_weather(NULL, true);
    if (!settle() || !w->cache.forecast.updated) return false;
    measure("current");
    time_t stamp = w->cache.forecast.updated;
    assert(!due(stamp+1799) && due(stamp+1800));
    for (unsigned page = HOURLY; page <= WEEKLY; ++page) {
        navigate(page);
        for (int i = 0; i < (page == HOURLY ? 6 : 2); ++i) {
            draw_weather(NULL, false);
            input_weather(NULL, dot);
        }
    }
    navigate(CURRENT);
    w->cache.forecast.updated -= TTL;
    assert(weather_poll() && w->job.kind == FETCH);
    if (!settle()) return false;
    ESP_LOGI("wx-test", "TTL_PAGES_PASS");
    navigate(SEARCH);
    assert(text_editor_set(&w->editor, "Paris"));
    input_weather(NULL, options);
    input_weather(NULL, confirm);
    if (!settle() || w->page != RESULTS || !w->count) return false;
    input_weather(NULL, confirm);
    bool fetched = settle() && matches_location() && !strcmp(w->cache.selected.country, "FR");
    if (fetched) {
        close_weather(NULL);
        assert(wifi_service_game_suspend());
        open_weather(NULL);
        draw_weather(NULL, true);
        assert(!w->online && !w->job.kind && !strcmp(status(), "Offline"));
        assert(matches_location() && !strcmp(w->cache.forecast.city.country, "FR"));
        ESP_LOGI("wx-test", "GEOCODE_OFFLINE_PASS");
        close_weather(NULL);
        wifi_service_game_resume();
        fetched = connected();
        open_weather(NULL);
    }
    select_city(original);
    if (!fetched || !settle() || !matches_location()) return false;
    close_weather(NULL);
    open_weather(NULL);
    assert(w->job.kind == IDLE && start_job(FETCH));
    close_weather(NULL);
    vTaskDelay(pdMS_TO_TICKS(250));
    measure("after");
    return true;
}

static void check_weather(void *done)
{
    input_method_t original = text_input_method();
    ui_language_t lang = ui_language();
    for (int m = 0; m < INPUT_METHOD_COUNT; m++) {
        text_set_input_method(m);
        ui_set_language(m == INPUT_BINARY ? UI_ENGLISH : UI_KOREAN);
        test_web_inputs();
        test_wifi_input();
        test_easymsg_input();
        open_weather(NULL);
        assert(w);
        cancel_job();
        navigate(SEARCH);
        test_input_screen(&weather_app, &w->editor, false);
        assert(w->page == LOCATIONS);
        close_weather(NULL);
        ESP_LOGI("wx-test", "EDITORS_PASS method=%d", m);
    }
    test_code();
    bool ok = test_forecast();
    close_weather(NULL);
    ui_set_language(lang);
    text_set_input_method(original);
    ESP_LOGI("wx-test", "WEATHER_%s", ok ? "PASS" : "FAIL");
    xSemaphoreGive((SemaphoreHandle_t)done);
    vTaskDelete(NULL);
}

void weather_test_run(void)
{
    SemaphoreHandle_t done = xSemaphoreCreateBinary();
    assert(done && xTaskCreate(check_weather, "verify", 8192, done, 2, NULL) == pdPASS);
    xSemaphoreTake(done, portMAX_DELAY);
    vSemaphoreDelete(done);
    vTaskDelay(pdMS_TO_TICKS(200));
}
