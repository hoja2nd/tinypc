#include "input_history.h"

#include <stdio.h>
#include <string.h>

static const char *const path = "input-history.v1";

esp_err_t input_history_load(input_history_t *history)
{
    size_t size;
    esp_err_t result = storage_read(path, history, sizeof(*history), &size);
    if (result == ESP_OK && size != sizeof(*history)) {
        result = ESP_ERR_INVALID_SIZE;
    }
    if (result != ESP_OK) {
        memset(history, 0, sizeof(*history));
        return result;
    }
    for (size_t index = 0; index < INPUT_HISTORY_COUNT; ++index) {
        if (!memchr(history->entries[index], '\0', sizeof(history->entries[index]))) {
            memset(history, 0, sizeof(*history));
            return ESP_ERR_INVALID_SIZE;
        }
    }
    return ESP_OK;
}

esp_err_t input_history_record(input_history_t *history, const char *text)
{
    size_t size = strnlen(text, TEXT_EDITOR_LIMIT + 1);
    if (size > TEXT_EDITOR_LIMIT) {
        return ESP_ERR_INVALID_SIZE;
    }
    if (size == 0 || strcmp(history->entries[0], text) == 0) {
        return ESP_OK;
    }
    input_history_t next = *history;
    size_t index = 1;
    while (index < INPUT_HISTORY_COUNT - 1 && strcmp(next.entries[index], text) != 0) {
        ++index;
    }
    memmove(next.entries + 1, next.entries, sizeof(next.entries[0]) * index);
    memset(next.entries[0], 0, sizeof(next.entries[0]));
    memcpy(next.entries[0], text, size);
    esp_err_t result = storage_replace(path, &next, sizeof(next));
    if (result == ESP_OK) {
        *history = next;
    }
    return result;
}

unsigned input_history_size(const input_history_t *history)
{
    unsigned size = 0;
    while (size < INPUT_HISTORY_COUNT && history->entries[size][0]) {
        ++size;
    }
    return size;
}

unsigned input_url_suggestions(const char *prefix, char suggestions[URL_SUGGESTION_COUNT][TEXT_EDITOR_LIMIT + 1])
{
    static const char *const starts[] = {"https://", "http://", "www."};
    static const char *const suffixes[] = {".com", ".org", ".kr"};
    unsigned count = 0;
    size_t size = strlen(prefix);
    for (unsigned index = 0; index < URL_SUGGESTION_COUNT; ++index) {
        if (size < strlen(starts[index]) && strncmp(starts[index], prefix, size) == 0) {
            strcpy(suggestions[count++], starts[index]);
        }
    }
    if (count != 0) {
        return count;
    }

    const char *host = strstr(prefix, "://");
    bool has_scheme = host != NULL;
    if (has_scheme && strncmp(prefix, "https://", 8) != 0 && strncmp(prefix, "http://", 7) != 0) {
        return 0;
    }
    host = has_scheme ? host + 3 : prefix;
    if (!*host || size + 12 > TEXT_EDITOR_LIMIT ||
        strspn(host, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") != strlen(host)) {
        return 0;
    }
    const char *scheme = has_scheme ? "" : "https://";
    const char *hostname = strncmp(host, "www.", 4) == 0 ? host + 4 : host;
    if (!*hostname) {
        return 0;
    }
    if (strchr(hostname, '.')) {
        if (!has_scheme) {
            snprintf(suggestions[count++], TEXT_EDITOR_LIMIT + 1, "https://%s", prefix);
        }
        return count;
    }
    for (unsigned index = 0; index < URL_SUGGESTION_COUNT; ++index) {
        snprintf(suggestions[count++], TEXT_EDITOR_LIMIT + 1, "%s%s%s", scheme, prefix, suffixes[index]);
    }
    return count;
}
