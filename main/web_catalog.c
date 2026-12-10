#include "web_catalog.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "sdkconfig.h"
#include "storage.h"
#include "utf8.h"
#include "web_fetch.h"

#if CONFIG_TINYPC_NETWORK_TESTS
static const char presets_file[] = "web-presets-test.v1";
static const char visits_file[] = "web-history-test.v1";
static const char searches_file[] = "web-queries-test.v1";
static const char favorites_file[] = "web-favorites-test.v1";
#else
static const char presets_file[] = "web-presets.v1";
static const char visits_file[] = "web-history.v1";
static const char searches_file[] = "web-queries.v1";
static const char favorites_file[] = "web-favorites.v1";
#endif

static const web_preset_t defaults[] = {
    {"Wikipedia", "https://www.wikipedia.org/"},
    {"Espressif", "https://www.espressif.com/"},
    {"DuckDuckGo Lite", "https://lite.duckduckgo.com/lite/"},
};

static size_t trimmed(const char **input)
{
    while (isspace((unsigned char)**input)) {
        ++*input;
    }
    size_t size = strlen(*input);
    while (size && isspace((unsigned char)(*input)[size - 1])) {
        --size;
    }
    return size;
}

static bool ip_literal(const char *host, int family)
{
    struct in6_addr address;
    return inet_pton(family, host, &address) == 1;
}

static bool domain(const char *host, size_t length)
{
    size_t label = 0;
    bool dot = false;
    bool tld_letter = false;
    if (length && host[length - 1] == '.') {
        --length;
    }
    for (size_t i = 0; i < length; ++i) {
        unsigned char byte = host[i];
        if (byte == '.') {
            if (!label || host[i - 1] == '-') {
                return false;
            }
            dot = true;
            label = 0;
            tld_letter = false;
        } else {
            if ((!isalnum(byte) && byte != '-') || (!label && byte == '-') || ++label > 63) {
                return false;
            }
            tld_letter |= isalpha(byte) != 0;
        }
    }
    return length && dot && label && host[length - 1] != '-' && tld_letter;
}

web_input_t web_classify_input(const char *input, char address[WEB_URL_LIMIT + 1])
{
    size_t size = trimmed(&input);
    if (!size || size > WEB_URL_LIMIT) {
        return WEB_INPUT_INVALID;
    }
    char text[WEB_URL_LIMIT + 1];
    memcpy(text, input, size);
    text[size] = '\0';
    if (!strncasecmp(text, "http://", 7) || !strncasecmp(text, "https://", 8)) {
        return web_resolve(NULL, text, address) ? WEB_INPUT_ADDRESS : WEB_INPUT_INVALID;
    }
    if (strstr(text, "://")) {
        return WEB_INPUT_INVALID;
    }
    if (strpbrk(text, " \t\r\n")) {
        return web_search_url(text, address) ? WEB_INPUT_SEARCH : WEB_INPUT_INVALID;
    }
    char host[WEB_URL_LIMIT + 1];
    size_t authority = strcspn(text, "/?#");
    memcpy(host, text, authority);
    host[authority] = '\0';
    bool bracketed = host[0] == '[';
    bool bare_ipv6 = !bracketed && ip_literal(host, AF_INET6);
    if (!bracketed && !bare_ipv6) {
        char *port = strchr(host, ':');
        if (port) {
            *port = '\0';
        }
    }
    bool numeric = bracketed || bare_ipv6 || ip_literal(host, AF_INET);
    bool dotted_number = strchr(host, '.') && strspn(host, "0123456789.") == strlen(host);
    if (numeric || domain(host, strlen(host)) || !strcasecmp(host, "localhost")) {
        int count;
        if (bare_ipv6) {
            count = snprintf(host, sizeof(host), "http://[%.*s]%s", (int)authority, text, text + authority);
        } else {
            count = snprintf(host, sizeof(host), "%s://%s", numeric || !strcasecmp(host, "localhost") ? "http" : "https", text);
        }
        return count > 0 && count <= WEB_URL_LIMIT && web_resolve(NULL, host, address) ?
               WEB_INPUT_ADDRESS : WEB_INPUT_INVALID;
    }
    if (dotted_number) {
        return WEB_INPUT_INVALID;
    }
    return web_search_url(text, address) ? WEB_INPUT_SEARCH : WEB_INPUT_INVALID;
}

static bool valid_field(const char *field, size_t size)
{
    if (!field[0] || !memchr(field, '\0', size)) {
        return false;
    }
    while (*field) {
        const char *start = field;
        uint32_t cp = utf8_next(&field);
        if (cp < 32 || (cp == 0xfffd && field == start + 1)) {
            return false;
        }
    }
    return true;
}

static esp_err_t load_recent(const char *file, web_recent_t *recent)
{
    size_t size;
    esp_err_t result = storage_read(file, recent, sizeof(*recent), &size);
    if (result == ESP_OK) {
        if (size != sizeof(*recent) || recent->count > WEB_RECENT_LIMIT) {
            result = ESP_ERR_INVALID_SIZE;
        }
        for (unsigned i = 0; result == ESP_OK && i < recent->count; ++i) {
            if (!valid_field(recent->urls[i], sizeof(recent->urls[i]))) {
                result = ESP_ERR_INVALID_STATE;
            }
        }
    }
    if (result != ESP_OK) {
        memset(recent, 0, sizeof(*recent));
    }
    return result;
}

void web_recent_load(web_recent_t *recent, bool queries)
{
    load_recent(queries ? searches_file : visits_file, recent);
}

esp_err_t web_recent_record(web_recent_t *recent, const char *input, bool queries)
{
    size_t length = trimmed(&input);
    if (!length || length > WEB_URL_LIMIT) {
        return ESP_ERR_INVALID_ARG;
    }
    unsigned index = 0;
    while (index < recent->count &&
           (strncmp(recent->urls[index], input, length) || recent->urls[index][length])) {
        ++index;
    }
    if (index == 0 && recent->count) {
        return ESP_OK;
    }
    web_recent_t *updated = malloc(sizeof(*updated));
    if (!updated) {
        return ESP_ERR_NO_MEM;
    }
    *updated = *recent;
    if (index == updated->count && updated->count < WEB_RECENT_LIMIT) {
        ++updated->count;
    }
    unsigned shift = index < WEB_RECENT_LIMIT ? index : WEB_RECENT_LIMIT - 1;
    memmove(updated->urls + 1, updated->urls, shift * sizeof(updated->urls[0]));
    memset(updated->urls[0], 0, sizeof(updated->urls[0]));
    memcpy(updated->urls[0], input, length);
    esp_err_t result = storage_replace(queries ? searches_file : visits_file, updated, sizeof(*updated));
    if (result == ESP_OK) {
        *recent = *updated;
    }
    free(updated);
    return result;
}

static bool valid_presets(const web_presets_t *presets)
{
    if (presets->count > WEB_PRESET_LIMIT) {
        return false;
    }
    for (unsigned i = 0; i < presets->count; ++i) {
        const web_preset_t *site = &presets->entries[i];
        char normalized[WEB_URL_LIMIT + 1];
        if (!valid_field(site->name, sizeof(site->name)) || !valid_field(site->url, sizeof(site->url)) ||
            !web_resolve(NULL, site->url, normalized)) {
            return false;
        }
    }
    return true;
}

esp_err_t web_presets_save(const web_presets_t *presets)
{
    return valid_presets(presets) ? storage_replace(presets_file, presets, sizeof(*presets)) : ESP_ERR_INVALID_ARG;
}

static const char *without_scheme(const char *url)
{
    const char *split = strstr(url, "://");
    return split ? split + 3 : url;
}

static esp_err_t load_presets(web_presets_t *presets, const char *file, const char *legacy)
{
    size_t size;
    esp_err_t result = storage_read(file, presets, sizeof(*presets), &size);
    if (result == ESP_OK && size == sizeof(*presets) && valid_presets(presets)) {
        return ESP_OK;
    }
    memset(presets, 0, sizeof(*presets));
    memcpy(presets->entries, defaults, sizeof(defaults));
    presets->count = sizeof(defaults) / sizeof(defaults[0]);
    if (result != ESP_ERR_NOT_FOUND) {
        return result == ESP_OK ? ESP_ERR_INVALID_STATE : result;
    }
    web_recent_t *favorites = malloc(sizeof(*favorites));
    if (!favorites) {
        return ESP_ERR_NO_MEM;
    }
    result = load_recent(legacy, favorites);
    if (result == ESP_ERR_NOT_FOUND) {
        free(favorites);
        return ESP_OK;
    }
    if (result != ESP_OK) {
        free(favorites);
        return result;
    }
    for (unsigned i = 0; i < favorites->count; ++i) {
        web_preset_t *site = &presets->entries[presets->count];
        if (!web_resolve(NULL, favorites->urls[i], site->url)) {
            free(favorites);
            return ESP_ERR_INVALID_STATE;
        }
        const char *host = without_scheme(site->url);
        size_t bytes = strcspn(host, "/?");
        snprintf(site->name, sizeof(site->name), "%.*s", (int)(bytes < WEB_PRESET_NAME ? bytes : WEB_PRESET_NAME), host);
        ++presets->count;
    }
    free(favorites);
    return valid_presets(presets) ? storage_replace(file, presets, sizeof(*presets)) : ESP_ERR_INVALID_STATE;
}

esp_err_t web_presets_load(web_presets_t *presets)
{
    return load_presets(presets, presets_file, favorites_file);
}

static void add_completion(web_completion_t *items, unsigned *count, const char *input,
                           const char *label, bool address, const char *prefix, size_t size)
{
    const char *host = without_scheme(input);
    const char *site = !strncasecmp(host, "www.", 4) ? host + 4 : host;
    if (*count >= WEB_COMPLETION_LIMIT ||
        (strncasecmp(input, prefix, size) && strncasecmp(label, prefix, size) &&
         (!address || (strncasecmp(host, prefix, size) && strncasecmp(site, prefix, size))))) {
        return;
    }
    if (strlen(input) == size && !strncasecmp(input, prefix, size)) {
        return;
    }
    for (unsigned i = 0; i < *count; ++i) {
        if (!strcmp(input, items[i].input)) {
            return;
        }
    }
    items[(*count)++] = (web_completion_t){label, input, address};
}

unsigned web_complete(const web_presets_t *presets, const web_recent_t *visited, const web_recent_t *queries,
                      const char *prefix, web_completion_t suggestions[WEB_COMPLETION_LIMIT])
{
    unsigned count = 0;
    size_t size = trimmed(&prefix);
    // Keep recent searches and addresses available even with an empty input.
    if (size) {
        for (unsigned i = 0; i < presets->count; ++i) {
            const web_preset_t *preset = &presets->entries[i];
            add_completion(suggestions, &count, preset->url, preset->name, true, prefix, size);
        }
    }
    for (unsigned i = 0; i < WEB_RECENT_LIMIT; ++i) {
        if (i < visited->count) {
            add_completion(suggestions, &count, visited->urls[i], without_scheme(visited->urls[i]), true, prefix, size);
        }
        if (i < queries->count) {
            add_completion(suggestions, &count, queries->urls[i], queries->urls[i], false, prefix, size);
        }
    }
    if (!size) {
        for (unsigned i = 0; i < presets->count; ++i) {
            const web_preset_t *preset = &presets->entries[i];
            add_completion(suggestions, &count, preset->url, preset->name, true, prefix, size);
        }
    }
    return count;
}

#if CONFIG_TINYPC_NETWORK_TESTS
#include <assert.h>
#include "esp_log.h"

void web_catalog_test(void)
{
    static const char legacy[] = "web-test-legacy-favorites.v1";
    static const char migrated[] = "web-test-presets-migration.v1";
    char url[WEB_URL_LIMIT + 1];
    assert(web_classify_input("  example.com:8080/path ", url) == WEB_INPUT_ADDRESS);
    assert(!strcmp(url, "https://example.com:8080/path"));
    assert(web_classify_input("192.0.2.7:8080", url) == WEB_INPUT_ADDRESS && !strcmp(url, "http://192.0.2.7:8080"));
    assert(web_classify_input("2001:db8::1", url) == WEB_INPUT_ADDRESS && !strcmp(url, "http://[2001:db8::1]"));
    assert(web_classify_input("ESP32", url) == WEB_INPUT_SEARCH && strstr(url, "q=ESP32"));
    assert(web_classify_input("edge cases", url) == WEB_INPUT_SEARCH && strstr(url, "q=edge%20cases"));
    assert(web_classify_input("999.0.0.1", url) == WEB_INPUT_INVALID);
    assert(web_classify_input("https://name@example.com", url) == WEB_INPUT_INVALID);

    web_presets_t *presets = calloc(1, sizeof(*presets));
    web_recent_t *fixtures = calloc(2, sizeof(*fixtures));
    assert(presets && fixtures);
    static const web_recent_t saved = {.count = 2, .urls = {"https://example.com/a", "http://192.0.2.7/old"}};
    fixtures[0] = saved;
    ESP_ERROR_CHECK(storage_replace(legacy, &fixtures[0], sizeof(*fixtures)));
    ESP_ERROR_CHECK(load_presets(presets, migrated, legacy));
    assert(presets->count == sizeof(defaults) / sizeof(defaults[0]) + 2);
    assert(!strcmp(presets->entries[presets->count - 2].url, fixtures[0].urls[0]));
    assert(!strcmp(presets->entries[presets->count - 1].url, fixtures[0].urls[1]));
    memset(presets, 0, sizeof(*presets));
    ESP_ERROR_CHECK(load_presets(presets, migrated, legacy));
    assert(!strcmp(presets->entries[presets->count - 2].url, fixtures[0].urls[0]));
    fixtures[1].count = 1;
    strcpy(fixtures[1].urls[0], "example docs");
    web_completion_t picks[WEB_COMPLETION_LIMIT];
    assert(web_complete(presets, &fixtures[0], &fixtures[1], "exa", picks) == 2);
    assert(picks[0].address && !strcmp(picks[0].input, "https://example.com/a"));
    assert(!picks[1].address && !strcmp(picks[1].input, "example docs"));
    free(fixtures);
    free(presets);
    ESP_LOGI("web-test", "INPUT_COMPLETION_AND_PRESET_MIGRATION_PASS");
}
#endif
