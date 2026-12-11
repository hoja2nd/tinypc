#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include "display.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "system_clock.h"
#include "storage.h"
#include "web_fetch.h"
#include "wifi_service.h"

static const char *TAG = "web-test";

static const struct {
    const char *name;
    const char *url;
    const char *body[4];
    const char *chrome[4];
} reading_cases[] = {
    {"wiki", "https://en.wikipedia.org/wiki/ESP32",
     {"low-cost", "Xtensa", "Wi-Fi", "Development boards"},
     {"Jump to content", "Toggle the table of contents", "edit source", "Categories"}},
    {"news", "https://www.theguardian.com/lifeandstyle/2019/jul/23/apollo-11-moon-landing-computers-notes-queries",
     {"moon mission", "modern smartphone", "Apollo", "guidance"},
     {"Skip to main content", "Sign in", "Most viewed", "Share"}},
    {"docs", "https://docs.python.org/3/tutorial/introduction.html",
     {"Informal Introduction", "Using Python as a Calculator", "Numbers", "Lists"},
     {"Table of Contents", "Previous topic", "Next topic", "Quick search"}},
    {"blog", "https://danluu.com/slow-device/",
     {"How web bloat impacts", "slow devices", "CPU", "browser"},
     {"Patreon", "Follow me", "Twitter", "RSS"}},
};

static size_t marker_bytes(const web_document_t *doc, const char *const markers[4], unsigned *hits)
{
    size_t bytes = 0;
    bool found[4] = {0};
    *hits = 0;
    enum { STEP = 512 };
    char block[STEP + 48];
    for (size_t offset = 0; offset < doc->text_size; offset += STEP) {
        if (!web_body_read(doc, offset, block, sizeof(block))) {
            break;
        }
        for (unsigned i = 0; i < 4; ++i) {
            const char *match = block;
            size_t length = strlen(markers[i]);
            while ((match = strstr(match, markers[i])) && match - block < STEP) {
                found[i] = true;
                bytes += length;
                match += length;
            }
        }
    }
    for (unsigned i = 0; i < 4; ++i) {
        *hits += found[i];
    }
    return bytes;
}

static bool wiki_language_sample_hidden(const web_document_t *doc)
{
    const char *const language_labels[4] = {"Català", "Čeština", "Bahasa Indonesia", "Tiếng Việt"};
    unsigned hits;
    return marker_bytes(doc, language_labels, &hits) == 0;
}

void web_test_compare_reading(void)
{
    web_document_t *doc = calloc(1, sizeof(*doc));
    assert(doc);
    struct tm now;
    for (unsigned i = 0; i < 200 && !system_clock_local(&now); ++i) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    atomic_bool cancelled = ATOMIC_VAR_INIT(false);
    const unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    for (unsigned i = 0; i < sizeof(reading_cases) / sizeof(reading_cases[0]); ++i) {
        char error[64] = {0};
        int64_t start = esp_timer_get_time();
        bool ok = web_fetch(doc, reading_cases[i].url, &cancelled, error);
        unsigned elapsed = (esp_timer_get_time() - start) / 1000;
        unsigned content, chrome;
        size_t junk = marker_bytes(doc, reading_cases[i].chrome, &chrome);
        marker_bytes(doc, reading_cases[i].body, &content);
        size_t total = 0, available = 0;
        storage_space(&total, &available);
        ESP_LOGI(TAG, "READING_BENCH %s ok=%d ms=%u body=%u clipped=%d content=%u/4 chrome=%u/4 junk=%u "
                      "heap=%u min=%u largest=%u fs=%u wifi=%d %s",
                 reading_cases[i].name, ok, elapsed, (unsigned)doc->text_size, doc->clipped, content,
                 chrome, (unsigned)junk, (unsigned)heap_caps_get_free_size(caps),
                 (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps),
                 (unsigned)(total - available), wifi_service_status(), error);
        if (ok && !strcmp(reading_cases[i].name, "wiki")) {
            ESP_LOGI(TAG, "WIKIPEDIA_ESP32_LANGUAGE_MENU_%s",
                     doc->link_count && wiki_language_sample_hidden(doc) ? "PASS" : "FAIL");
        }
    }
    web_document_reset(doc);
    free(doc);
    ESP_LOGI(TAG, "READING_BENCH_DONE");
}

void web_test_reading(void)
{
    web_document_t *doc = calloc(1, sizeof(*doc));
    html_reader_t *reader = calloc(1, sizeof(*reader));
    assert(doc && reader);
    html_reader_init(reader, doc);
    reader->wikipedia = true;
    static const char start[] = "<html class='vector-feature-toc-pinned'><body><header>Header</header><p>Outer</p><main><nav>Menu</nav>"
                                "<article><h1>본문</h1><p>내용";
    html_reader_read(reader, start, sizeof(start) - 1, false);
    for (unsigned i = 0; i < 600; ++i) {
        html_reader_read(reader, " twelve bytes", sizeof(" twelve bytes") - 1, false);
    }
    static const char end[] = "</p><div id='cookie-banner'><div>Cookie test noise</div></div>"
                              "<h2>표</h2><table><tr><th>종류</th><td>기기</td></tr></table>"
                              "<p>마지막 <a href='/article'>문서 링크</a></p><img src='image.png'>"
                              "</article></main><footer>Footer</footer></body></html>";
    html_reader_read(reader, end, sizeof(end) - 1, false);
    html_reader_finish(reader);
    char tail[192];
    assert(doc->text_size > WEB_BODY_RAM && doc->cache_slot && strstr(doc->body, "\x01" "본문\n내용"));
    assert(web_body_read(doc, doc->text_size - sizeof(tail) + 1, tail, sizeof(tail)));
    assert(strstr(tail, "\x01" "표\n종류 | 기기\n마지막 문서 링크"));
    assert(!strstr(doc->body, "Outer") && !strstr(doc->body, "Menu") && !strstr(tail, "Cookie test noise"));
    assert(!strstr(tail, "Footer") && doc->image_count == 1 && doc->link_count == 1 && !doc->clipped);
    web_document_reset(doc);
    html_reader_init(reader, doc);
    reader->wikipedia = true;
    static const char wiki_page[] = "<main><h1>서울특별시</h1>"
                                    "<div id='p-lang-btn' class='vector-dropdown mw-portlet-lang'>"
                                    "<div class='vector-dropdown-content'><ul><li><a href='https://de.wikipedia.org/wiki/Seoul'>"
                                    "Deutsch</a></li></ul><a href='/language-edit'>언어 링크 편집</a></div></div>"
                                    "<ul><li class='interlanguage-link'><a href='/wiki/S%C3%A9oul'>Français</a></li></ul>"
                                    "<table class='infobox'><tr><th><div><a href='/wiki/국가'>국가</a></div></th>"
                                    "<td><img src='flag.png'><table><tr><td>가려진 국가 정보</td></tr></table></td></tr>"
                                    "<tr><td>Country:<td>Hidden country</tr>"
                                    "<tr><th>지역</th><td>수도권</td></tr></table>"
                                    "<p>대한민국의 서울특별시는 <a href='/wiki/한강'>한강</a>이 흐르는 도시다.</p>"
                                    "<table><tr><th>국가</th><td>대한민국</td></tr></table></main>";
    for (size_t offset = 0; offset < sizeof(wiki_page) - 1; ++offset) {
        html_reader_read(reader, wiki_page + offset, 1, false);
    }
    html_reader_finish(reader);
    assert(!strcmp(doc->body, "\x01" "서울특별시\n지역 | 수도권\n대한민국의 서울특별시는 한강이 흐르는 도시다.\n국가 | 대한민국"));
    assert(doc->link_count == 1 && !strcmp(doc->links[0].href, "/wiki/한강") && !doc->image_count);
    ESP_LOGI(TAG, "WIKIPEDIA_LANGUAGE_MENU_AND_COUNTRY_FIXTURE_PASS");
    web_document_reset(doc);
    html_reader_init(reader, doc);
    static const char generic[] = "<div><a href='/one'>Home</a> <a href='/two'>Products</a></div>"
                                  "<div><h2>Real title</h2><p>A short paragraph with an <a href='/ref'>internal link</a>.</p>"
                                  "<div role='complementary'><p>Unwanted sidebar paragraph</p></div></div>";
    html_reader_read(reader, generic, sizeof(generic) - 1, false);
    html_reader_finish(reader);
    assert(strstr(doc->body, "Real title") && strstr(doc->body, "internal link") &&
           !strstr(doc->body, "Home") && !strstr(doc->body, "sidebar") && doc->link_count == 1);
    web_document_reset(doc);
    html_reader_init(reader, doc);
    html_reader_read(reader, "<body>Short plain block</body>", sizeof("<body>Short plain block</body>") - 1, false);
    html_reader_finish(reader);
    assert(!strcmp(doc->body, "Short plain block") && !doc->cache_slot);
    free(reader);
    free(doc);
    ESP_LOGI(TAG, "READING_BODY_AND_LONG_TEXT_PASS");
}

void web_test_after_close(void)
{
    web_document_t *doc = calloc(1, sizeof(*doc));
    assert(doc);
    char error[64] = {0};
    atomic_bool cancelled = ATOMIC_VAR_INIT(false);
    if (wifi_service_status() == WIFI_STATUS_CONNECTED &&
        web_fetch(doc, "https://www.iana.org/help/example-domains", &cancelled, error)) {
        ESP_LOGI(TAG, "WIFI_HTTPS_AFTER_BROWSER_CLOSE_PASS");
    } else {
        ESP_LOGW(TAG, "WIFI_HTTPS_AFTER_BROWSER_CLOSE_FAILED wifi=%d %s", wifi_service_status(), error);
    }
    web_document_reset(doc);
    free(doc);
}

void web_test_display(void)
{
    static const uint8_t png[] = {
        0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
        0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x01,
        0x08, 0x02, 0x00, 0x00, 0x00, 0x7b, 0x40, 0xe8, 0xdd, 0x00, 0x00, 0x00,
        0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0x00, 0x04,
        0xff, 0x01, 0x07, 0x00, 0x01, 0xff, 0xe2, 0x23, 0x9e, 0x59, 0x00, 0x00,
        0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
    }; // Two RGB pixels, red and blue.
    atomic_bool cancelled = ATOMIC_VAR_INIT(false);
    web_image_t image = {0};
    assert(!web_image_decode(&image, WEB_IMAGE_PNG, png, sizeof(png), &cancelled));
    assert(image.width == 2 && image.height == 1 && image.pixels[0] == 0xf800 && image.pixels[1] == 0x001f);
    ESP_ERROR_CHECK(display_image(8, 8, image.width, image.height, image.pixels));
    free(image.pixels);
    ESP_LOGI(TAG, "IMAGE_LCD_TRANSFER_PASS");
}

static bool html_fixture(web_document_t *doc)
{
    static const char source[] = "<!doctype html><head><title>Tiny &amp; PC</title>"
        "<script>if (x < y) { test('invisible'); }</script></head><body>"
        "<!-- skip this --><style>ignore</style><p>안녕 &#xD55C;글 <a href='../next?a=1&amp;b=2'>Next</a></p>"
        "<img src='sample.png'><img src='data:image/png;fake'></body>";
    html_reader_t *reader = calloc(1, sizeof(*reader));
    assert(reader);
    html_reader_init(reader, doc);
    for (size_t i = 0; i < sizeof(source) - 1; ++i) {
        html_reader_read(reader, source + i, 1, false);
    }
    html_reader_finish(reader);
    free(reader);
    char absolute[WEB_URL_LIMIT + 1];
    return strcmp(doc->title, "Tiny & PC") == 0 && strcmp(doc->body, "안녕 한글 Next") == 0 &&
           doc->link_count == 1 && strcmp(doc->links[0].label, "Next") == 0 &&
           doc->image_count == 1 && strcmp(doc->images[0].href, "sample.png") == 0 &&
           web_resolve("https://example.com/path/inner/index.html", doc->links[0].href, absolute) &&
           strcmp(absolute, "https://example.com/path/next?a=1&b=2") == 0 &&
           !web_resolve("https://example.com", "javascript:alert(1)", absolute) &&
           web_search_url("tiny pc", absolute) && strstr(absolute, "q=tiny%20pc") != NULL;
}

static bool rejects_certificate(web_document_t *doc, const char *url, const char *expected,
                                const atomic_bool *cancelled, char error[64])
{
    for (unsigned attempt = 0; attempt < 2; ++attempt) {
        if (web_fetch(doc, url, cancelled, error)) {
            strcpy(error, "Unexpectedly accepted");
            return false;
        }
        if (strcmp(error, expected) == 0 || strcmp(error, "HTTPS certificate validation failed") == 0) {
            return true;
        }
    }
    return false;
}

static bool search_fixture(web_search_results_t *results)
{
    static const char html[] =
        "<form><select><option>Country A</option></select><a class='result-link' href='https://example.net/'>Fake</a>"
        "<td class='result-snippet'>Settings body</td></form>"
        "<a class='decoration result-link' href='//duckduckgo.com/l/?rut=x&amp;uddg=https%3A%2F%2Fexample.com%2Ftest%3Fa%3D1%252B2'>"
        "ESP32 &amp; 한글</a><td class='result-snippet'><b>요약</b> here</td>"
        "<a class='result-link' href='//duckduckgo.com/l/?uddg=javascript%3Abad()'>Bad result</a>"
        "<td class='result-snippet'>Bad destination</td>";
    html_reader_t reader;
    html_search_init(&reader, results);
    for (unsigned i = 0; i < sizeof(html) - 1; ++i) {
        html_reader_read(&reader, html + i, 1, false);
    }
    const web_search_result_t *hit = &results->items[0];
    if (results->count != 1 || results->blocked || strcmp(hit->title, "ESP32 & 한글") ||
        strcmp(hit->snippet, "요약 here") || strcmp(hit->url, "https://example.com/test?a=1%2B2")) {
        return false;
    }
    memset(results, 0, sizeof(*results));
    html_search_init(&reader, results);
    static const char challenge[] = "<form action='//duckduckgo.com/anomaly.js'><select><option>Korea</option></select></form>";
    html_reader_read(&reader, challenge, sizeof(challenge) - 1, false);
    return results->blocked && results->count == 0;
}

static void verify_image(web_document_t *doc, const char *url, const char *tag, const atomic_bool *cancelled)
{
    char error[64] = {0};
    int64_t start = esp_timer_get_time();
    if (!web_fetch(doc, url, cancelled, error)) {
        ESP_LOGW(TAG, "IMAGE_FIXTURE_MISSING %s %s", tag, error);
        return;
    }
    const web_image_t *image = &doc->image;
    if (image->width != 160 || image->height != 80 || !image->pixels ||
        (image->pixels[8] & 0xf800) < 0xe000 || (image->pixels[152] & 31) < 28) {
        ESP_LOGE(TAG, "FAIL %s thumbnail or color mismatch (%ux%u)", tag, image->width, image->height);
        return;
    }
    ESP_LOGI(TAG, "%s_IMAGE_PASS %ux%u ms=%lld heap=%u minimum=%u largest=%u", tag, image->width, image->height,
             (long long)((esp_timer_get_time() - start) / 1000),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
}

void web_test_run(bool local_fixtures)
{
    web_document_t *doc = calloc(1, sizeof(*doc));
    if (!doc || !html_fixture(doc)) {
        ESP_LOGE(TAG, "FAIL streaming HTML fixture");
        free(doc);
        return;
    }
    ESP_LOGI(TAG, "HTML_UTF8_LINK_PASS");
    struct tm now;
    for (unsigned i = 0; i < 200 && !system_clock_local(&now); ++i) {
        vTaskDelay(pdMS_TO_TICKS(100));
    }
    char error[64] = {0};
    atomic_bool cancelled = ATOMIC_VAR_INIT(false);
    int64_t start = esp_timer_get_time();
    if (web_fetch(doc, "http://info.cern.ch/hypertext/WWW/TheProject.html", &cancelled, error) && doc->body[0]) {
        ESP_LOGI(TAG, "HTTP_DIRECT_PASS ms=%lld bytes=%u", (long long)((esp_timer_get_time() - start) / 1000),
                 (unsigned)doc->text_size);
    } else {
        ESP_LOGW(TAG, "HTTP_DIRECT_MISSING %s", error);
    }
    start = esp_timer_get_time();
    if (!web_fetch(doc, "https://www.iana.org/help/example-domains", &cancelled, error) || !strstr(doc->body, "Example Domains")) {
        ESP_LOGE(TAG, "FAIL verified HTTPS %s", error);
        free(doc);
        return;
    }
    unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI(TAG, "HTTPS_VERIFIED_PASS ms=%lld heap=%u minimum=%u largest=%u body=%u links=%u",
             (long long)((esp_timer_get_time() - start) / 1000), (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps),
             (unsigned)doc->text_size, doc->link_count);
    if (!rejects_certificate(doc, "https://www.iana.org./", "HTTPS certificate hostname mismatch", &cancelled, error)) {
        ESP_LOGE(TAG, "FAIL invalid certificate check %s", error);
    } else {
        ESP_LOGI(TAG, "BAD_CERTIFICATE_REJECTED_PASS");
    }
    if (local_fixtures) {
        if (!rejects_certificate(doc, "https://192.168.137.1:8843/", "HTTPS certificate has expired", &cancelled, error)) {
            ESP_LOGW(TAG, "EXPIRED_CERTIFICATE_FIXTURE_MISSING %s", error);
        } else {
            ESP_LOGI(TAG, "EXPIRED_CERTIFICATE_REJECTED_PASS");
        }
        verify_image(doc, "http://192.168.137.1:8844/red-blue.jpg", "JPEG", &cancelled);
        verify_image(doc, "http://192.168.137.1:8844/red-blue.png", "PNG", &cancelled);
        if (!web_fetch(doc, "http://192.168.137.1:8844/oversize.png", &cancelled, error) &&
            strcmp(error, "Image exceeds 32 KiB limit") == 0) {
            ESP_LOGI(TAG, "OVERSIZE_IMAGE_REJECTED_PASS");
        } else {
            ESP_LOGW(TAG, "OVERSIZE_FIXTURE_MISSING %s", error);
        }
        if (!web_fetch(doc, "http://192.168.137.1:8844/corrupt.png", &cancelled, error) &&
            strcmp(error, "Invalid PNG data") == 0) {
            ESP_LOGI(TAG, "MALFORMED_IMAGE_REJECTED_PASS");
        } else {
            ESP_LOGW(TAG, "MALFORMED_FIXTURE_MISSING %s", error);
        }
    }
    char search[WEB_URL_LIMIT + 1];
    assert(web_search_site("https://www.wikipedia.org/") == WEB_SITE_WIKIPEDIA);
    assert(web_search_site("https://lite.duckduckgo.com/lite/") == WEB_SITE_DDG);
    assert(web_search_site("https://lite.duckduckgo.com/lite/?q=ESP32") == WEB_SITE_NONE);
    web_search_results_t *results = calloc(1, sizeof(*results));
    assert(results);
    if (web_site_search_url(WEB_SITE_WIKIPEDIA, "서울", search) &&
        web_search_fetch(results, search, &cancelled, error) && results->count > 1 &&
        strstr(results->items[0].title, "서울") && web_fetch(doc, results->items[0].url, &cancelled, error) &&
        strstr(doc->title, "서울") && strstr(doc->body, "서울")) {
        ESP_LOGI(TAG, "WIKIPEDIA_SITE_SEARCH_PASS hits=%u text=%u heap=%u minimum=%u largest=%u",
                 results->count, (unsigned)doc->text_size, (unsigned)heap_caps_get_free_size(caps),
                 (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps));
        ESP_LOGI(TAG, "WIKIPEDIA_SEOUL_LANGUAGE_MENU_%s",
                 doc->link_count && wiki_language_sample_hidden(doc) ? "PASS" : "FAIL");
        ESP_LOGI(TAG, "WIKIPEDIA_SEOUL_COUNTRY_FIELD_%s",
                 strstr(doc->body, "\n국가 |") == NULL ? "PASS" : "FAIL");
    } else {
        ESP_LOGW(TAG, "WIKIPEDIA_SITE_SEARCH_MISSING %s", error);
    }
    web_document_reset(doc);
    free(doc);
    memset(results, 0, sizeof(*results));
    bool valid = results && search_fixture(results);
    if (!valid) {
        ESP_LOGE(TAG, "FAIL structured search fixture");
    } else if (web_site_search_url(WEB_SITE_DDG, "ESP32", search) && web_search_fetch(results, search, &cancelled, error) &&
               results->count && results->items[0].title[0] && results->items[0].snippet[0] &&
               strncmp(results->items[0].url, "https://", 8) == 0) {
        ESP_LOGI(TAG, "PUBLIC_SEARCH_PASS results=%u title=%u snippet=%u", results->count,
                 (unsigned)strlen(results->items[0].title), (unsigned)strlen(results->items[0].snippet));
    } else {
        ESP_LOGW(TAG, "PUBLIC_SEARCH_MISSING %s", error);
    }
    free(results);
    ESP_LOGI(TAG, "WEB_FIXTURE_FINISHED");
}
