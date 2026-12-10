#pragma once

#include <stdatomic.h>
#include "web_document.h"

bool web_resolve(const char *base, const char *target, char address[WEB_URL_LIMIT + 1]);
bool web_search_url(const char *query, char address[WEB_URL_LIMIT + 1]);
bool web_result_url(const char *href, size_t length, char address[WEB_URL_LIMIT + 1]);
bool web_search_fetch(web_search_results_t *results, const char *address, const atomic_bool *cancelled, char error[64]);
bool web_fetch(web_document_t *document, const char *address, const atomic_bool *cancelled, char error[64]);
