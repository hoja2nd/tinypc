#pragma once

#include "esp_err.h"
#include "web_document.h"

enum { WEB_PRESET_LIMIT = 16, WEB_PRESET_NAME = 64, WEB_RECENT_LIMIT = 6, WEB_COMPLETION_LIMIT = 4 };

typedef struct {
    char name[WEB_PRESET_NAME + 1];
    char url[WEB_URL_LIMIT + 1];
} web_preset_t;

typedef struct {
    unsigned count;
    char urls[WEB_RECENT_LIMIT][WEB_URL_LIMIT + 1];
} web_recent_t;

typedef struct {
    web_preset_t entries[WEB_PRESET_LIMIT];
    unsigned count;
} web_presets_t;

typedef struct {
    const char *label;
    const char *input;
    bool address;
} web_completion_t;

typedef enum { WEB_INPUT_INVALID, WEB_INPUT_ADDRESS, WEB_INPUT_SEARCH } web_input_t;

web_input_t web_classify_input(const char *input, char address[WEB_URL_LIMIT + 1]);
esp_err_t web_presets_load(web_presets_t *presets);
esp_err_t web_presets_save(const web_presets_t *presets);
void web_recent_load(web_recent_t *recent, bool queries);
esp_err_t web_recent_record(web_recent_t *recent, const char *input, bool queries);
unsigned web_complete(const web_presets_t *presets, const web_recent_t *visited, const web_recent_t *queries,
                      const char *prefix, web_completion_t suggestions[WEB_COMPLETION_LIMIT]);
