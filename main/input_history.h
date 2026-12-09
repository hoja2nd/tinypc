#pragma once

#include "storage.h"
#include "text_editor.h"

enum { INPUT_HISTORY_COUNT = 4, URL_SUGGESTION_COUNT = 3 };

typedef struct {
    char entries[INPUT_HISTORY_COUNT][TEXT_EDITOR_LIMIT + 1];
} input_history_t;

esp_err_t input_history_load(input_history_t *history);
esp_err_t input_history_record(input_history_t *history, const char *text);
unsigned input_history_size(const input_history_t *history);
unsigned input_url_suggestions(const char *prefix, char suggestions[URL_SUGGESTION_COUNT][TEXT_EDITOR_LIMIT + 1]);
