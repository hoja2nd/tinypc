#pragma once

#include <stdatomic.h>
#include "web_document.h"

bool web_resolve(const char *base, const char *target, char address[WEB_URL_LIMIT + 1]);
bool web_search_url(const char *query, char address[WEB_URL_LIMIT + 1]);
bool web_fetch(web_document_t *document, const char *address, const atomic_bool *cancelled, char error[64]);
