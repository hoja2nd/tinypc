#pragma once

#include <stdbool.h>
#include <stddef.h>
#include "web_image.h"

enum { WEB_URL_LIMIT = 256, WEB_TITLE_LIMIT = 95, WEB_BODY_LIMIT = 12288, WEB_LINK_LIMIT = 10, WEB_INLINE_IMAGES = 3 };
enum { WEB_SEARCH_LIMIT = 8, WEB_SNIPPET_LIMIT = 221 };

typedef struct {
    char title[WEB_TITLE_LIMIT + 1];
    char snippet[WEB_SNIPPET_LIMIT + 1];
    char url[WEB_URL_LIMIT + 1];
} web_search_result_t;

typedef struct {
    web_search_result_t items[WEB_SEARCH_LIMIT];
    unsigned count;
    bool blocked;
} web_search_results_t;

typedef struct {
    char href[WEB_URL_LIMIT + 1];
    char label[65];
} web_link_t;

typedef struct {
    char address[WEB_URL_LIMIT + 1];
    char title[WEB_TITLE_LIMIT + 1];
    char body[WEB_BODY_LIMIT + 1];
    web_link_t links[WEB_LINK_LIMIT];
    web_link_t images[WEB_INLINE_IMAGES];
    web_image_t image;
    unsigned link_count;
    unsigned image_count;
    bool clipped;
} web_document_t;

typedef struct {
    web_document_t *document;
    web_search_results_t *search;
    size_t body_size;
    size_t title_size;
    size_t label_size;
    size_t tag_size;
    size_t entity_size;
    int link;
    char tag[WEB_URL_LIMIT * 3 + 160];
    char entity[14];
    char suppress[9];
    char chrome[9];
    char primary[9];
    char quote;
    unsigned comment_dashes;
    bool markup;
    bool comment;
    bool overflow;
    bool head;
    bool title;
    bool in_form;
    bool in_select;
    unsigned chrome_depth;
    unsigned primary_depth;
    uint8_t capture;
} html_reader_t;

void html_reader_init(html_reader_t *reader, web_document_t *document);
void html_search_init(html_reader_t *reader, web_search_results_t *results);
void html_reader_read(html_reader_t *reader, const char *bytes, size_t size, bool plain);
void html_reader_finish(html_reader_t *reader);
