#include <stdlib.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "system_clock.h"
#include "web_fetch.h"

static const char *TAG = "web-test";

static bool html_fixture(web_document_t *doc)
{
    static const char source[] = "<!doctype html><head><title>Tiny &amp; PC</title>"
        "<script>if (x < y) { test('invisible'); }</script></head><body>"
        "<!-- skip this --><style>ignore</style><p>안녕 &#xD55C;글</p><a href='../next?a=1&amp;b=2'>Next</a></body>";
    html_reader_t reader;
    html_reader_init(&reader, doc);
    for (size_t i = 0; i < sizeof(source) - 1; ++i) {
        html_reader_read(&reader, source + i, 1, false);
    }
    char absolute[WEB_URL_LIMIT + 1];
    return strcmp(doc->title, "Tiny & PC") == 0 && strcmp(doc->body, "안녕 한글\nNext") == 0 &&
           doc->link_count == 1 && strcmp(doc->links[0].label, "Next") == 0 &&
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

void web_test_run(void)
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
    if (!rejects_certificate(doc, "https://192.168.137.1:8843/", "HTTPS certificate has expired", &cancelled, error)) {
        ESP_LOGW(TAG, "EXPIRED_CERTIFICATE_FIXTURE_MISSING %s", error);
    } else {
        ESP_LOGI(TAG, "EXPIRED_CERTIFICATE_REJECTED_PASS");
    }
    free(doc);
    ESP_LOGI(TAG, "WEB_FIXTURE_FINISHED");
}
