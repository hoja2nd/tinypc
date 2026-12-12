#pragma once

#include <stdatomic.h>
#include "web_document.h"

typedef enum { WEB_SITE_NONE, WEB_SITE_WIKIPEDIA, WEB_SITE_DDG } web_site_t;

enum { WEB_API_URL_LIMIT = 448 };
bool web_query_url(const char *prefix, const char *query, char address[WEB_URL_LIMIT + 1]);
bool web_fetch_json(const char *address, char *out, size_t capacity, const atomic_bool *cancelled);

bool web_resolve(const char *base, const char *target, char address[WEB_URL_LIMIT + 1]);
bool web_search_url(const char *query, char address[WEB_URL_LIMIT + 1]);
web_site_t web_search_site(const char *address);
bool web_site_search_url(web_site_t site, const char *query, char address[WEB_URL_LIMIT + 1]);
bool web_result_url(const char *href, size_t length, char address[WEB_URL_LIMIT + 1]);
bool web_search_fetch(web_search_results_t *results, const char *address, const atomic_bool *cancelled, char error[64]);
bool web_fetch(web_document_t *document, const char *address, const atomic_bool *cancelled, char error[64]);
