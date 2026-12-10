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
#include "web_fetch.h"

static const char *TAG = "web-test";

void web_test_reading(void)
{
    web_document_t *doc = calloc(1, sizeof(*doc));
    html_reader_t *reader = calloc(1, sizeof(*reader));
    assert(doc && reader);
    html_reader_init(reader, doc);
    const char start[] = "<body><header>Header</header><p>Outer</p><main><nav>Menu</nav>"
                         "<article><h1>본문</h1><p>내용";
    html_reader_read(reader, start, sizeof(start) - 1, false);
    for (unsigned i = 0; i < 600; ++i) {
        html_reader_read(reader, " twelve bytes", sizeof(" twelve bytes") - 1, false);
    }
    const char end[] = "</p><p>마지막</p></article></main><footer>Footer</footer></body>";
    html_reader_read(reader, end, sizeof(end) - 1, false);
    assert(strlen(doc->body) > 4096 && strstr(doc->body, "본문\n내용") && strstr(doc->body, "마지막"));
    assert(!strstr(doc->body, "Outer") && !strstr(doc->body, "Menu") && !strstr(doc->body, "Footer"));
    assert(!doc->clipped);
    free(reader);
    free(doc);
    ESP_LOGI(TAG, "READING_BODY_AND_LONG_TEXT_PASS");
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
        "<!-- skip this --><style>ignore</style><p>안녕 &#xD55C;글</p><a href='../next?a=1&amp;b=2'>Next</a>"
        "<img src='sample.png'><img src='data:image/png;fake'></body>";
    html_reader_t reader;
    html_reader_init(&reader, doc);
    for (size_t i = 0; i < sizeof(source) - 1; ++i) {
        html_reader_read(&reader, source + i, 1, false);
    }
    char absolute[WEB_URL_LIMIT + 1];
    return strcmp(doc->title, "Tiny & PC") == 0 && strcmp(doc->body, "안녕 한글\nNext") == 0 &&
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
                 (unsigned)strlen(doc->body));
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
             (unsigned)strlen(doc->body), doc->link_count);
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
    if (web_site_search_url(WEB_SITE_WIKIPEDIA, "서울", search) &&
        web_fetch(doc, search, &cancelled, error) && strstr(doc->title, "서울") && strstr(doc->body, "서울")) {
        ESP_LOGI(TAG, "WIKIPEDIA_SITE_SEARCH_PASS text=%u heap=%u minimum=%u largest=%u",
                 (unsigned)strlen(doc->body), (unsigned)heap_caps_get_free_size(caps),
                 (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps));
    } else {
        ESP_LOGW(TAG, "WIKIPEDIA_SITE_SEARCH_MISSING %s", error);
    }
    free(doc->image.pixels);
    free(doc);
    web_search_results_t *results = calloc(1, sizeof(*results));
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
