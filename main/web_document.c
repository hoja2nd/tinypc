#include "web_document.h"
#include "web_fetch.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <string.h>
#include <strings.h>
#include "storage.h"

enum { CAPTURE_NONE, CAPTURE_TITLE, CAPTURE_SNIPPET };
static const char *const cache_names[] = {"webpage-0.tmp", "webpage-1.tmp", "webpage-2.tmp"};
static atomic_uint cache_slots;

void web_cache_cleanup(void)
{
    for (unsigned i = 0; i < sizeof(cache_names) / sizeof(cache_names[0]); ++i) {
        storage_remove(cache_names[i]);
    }
}

static void release_cache(web_document_t *doc)
{
    if (doc->cache_slot) {
        unsigned slot = doc->cache_slot - 1;
        storage_remove(cache_names[slot]);
        atomic_fetch_and(&cache_slots, ~(1u << slot));
        doc->cache_slot = 0;
    }
}

void web_document_reset(web_document_t *doc)
{
    release_cache(doc);
    free(doc->image.pixels);
    memset(doc, 0, sizeof(*doc));
}

size_t web_body_read(const web_document_t *doc, size_t offset, char *buffer, size_t capacity)
{
    if (!capacity) {
        return 0;
    }
    size_t size = 0;
    if (offset < doc->text_size) {
        size = doc->text_size - offset;
        if (size >= capacity) {
            size = capacity - 1;
        }
        size_t ram = offset < WEB_BODY_RAM ? WEB_BODY_RAM - offset : 0;
        if (ram > size) {
            ram = size;
        }
        memcpy(buffer, doc->body + (ram ? offset : 0), ram);
        if (size > ram) {
            FILE *file = doc->cache_slot ? storage_open(cache_names[doc->cache_slot - 1], "rb") : NULL;
            size = ram + (file && !fseek(file, offset + ram - WEB_BODY_RAM, SEEK_SET) ?
                          fread(buffer + ram, 1, size - ram, file) : 0);
            if (file) {
                fclose(file);
            }
        }
    }
    buffer[size] = '\0';
    return size;
}

static void flush_block(html_reader_t *reader, bool end);

static bool body_visible(const html_reader_t *reader)
{
    return !reader->head && !reader->suppress[0] && !reader->chrome_depth &&
           !reader->section_skip && !reader->skip_country_row &&
           (!reader->primary[0] || reader->primary_depth);
}

static void append(char *text, size_t *length, size_t limit, const char *bytes, size_t count)
{
    if (count <= limit - *length) {
        memcpy(text + *length, bytes, count);
        *length += count;
        text[*length] = '\0';
    }
}

static void text_bytes(html_reader_t *reader, const char *bytes, size_t size)
{
    if (reader->search) {
        if (!reader->in_form && !reader->in_select && reader->search->count < WEB_SEARCH_LIMIT) {
            web_search_result_t *item = &reader->search->items[reader->search->count];
            if (reader->capture == CAPTURE_TITLE) {
                append(item->title, &reader->title_size, WEB_TITLE_LIMIT, bytes, size);
            } else if (reader->capture == CAPTURE_SNIPPET) {
                append(item->snippet, &reader->body_size, WEB_SNIPPET_LIMIT, bytes, size);
            }
        }
        return;
    }
    web_document_t *doc = reader->document;
    if (reader->title) {
        append(doc->title, &reader->title_size, WEB_TITLE_LIMIT, bytes, size);
    } else if (body_visible(reader)) {
        if (reader->block_size > sizeof(reader->block) - 8 && ((unsigned char)*bytes & 0xc0) != 0x80) {
            flush_block(reader, false);
        }
        append(reader->block, &reader->block_size, sizeof(reader->block) - 1, bytes, size);
        reader->block_links_text += reader->in_link ? size : 0;
        if (reader->link >= 0) {
            char *label = doc->links[reader->link].label;
            append(label, &reader->label_size, sizeof(doc->links[0].label) - 1, bytes, size);
        }
    }
}

static void space(html_reader_t *reader, char byte)
{
    if ((!reader->title && reader->head) || reader->suppress[0]) {
        return;
    }
    if (reader->search) {
        if (reader->capture && reader->search->count < WEB_SEARCH_LIMIT) {
            web_search_result_t *item = &reader->search->items[reader->search->count];
            bool title = reader->capture == CAPTURE_TITLE;
            size_t size = title ? reader->title_size : reader->body_size;
            const char *value = title ? item->title : item->snippet;
            if (size && value[size - 1] != ' ') {
                text_bytes(reader, " ", 1);
            }
        }
        return;
    }
    if (byte == '\n' && !reader->title && !reader->infobox_label) {
        if (body_visible(reader)) {
            flush_block(reader, true);
        }
        return;
    }
    const char *value = reader->title ? reader->document->title : reader->block;
    size_t length = reader->title ? reader->title_size : reader->block_size;
    if (length && value[length - 1] != ' ') {
        text_bytes(reader, " ", 1);
    }
}

static size_t encode_utf8(uint32_t code, char bytes[4])
{
    if (code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff) || code < 32) {
        return 0;
    }
    if (code < 0x80) {
        bytes[0] = code;
        return 1;
    }
    if (code < 0x800) {
        bytes[0] = 0xc0 | (code >> 6);
        bytes[1] = 0x80 | (code & 0x3f);
        return 2;
    }
    if (code < 0x10000) {
        bytes[0] = 0xe0 | (code >> 12);
        bytes[1] = 0x80 | ((code >> 6) & 0x3f);
        bytes[2] = 0x80 | (code & 0x3f);
        return 3;
    }
    bytes[0] = 0xf0 | (code >> 18);
    bytes[1] = 0x80 | ((code >> 12) & 0x3f);
    bytes[2] = 0x80 | ((code >> 6) & 0x3f);
    bytes[3] = 0x80 | (code & 0x3f);
    return 4;
}

static size_t decode_entity(const char *name, char value[4])
{
    static const struct { const char *name; char byte; } named[] = {
        {"amp", '&'}, {"lt", '<'}, {"gt", '>'}, {"quot", '"'}, {"apos", '\''}, {"nbsp", ' '},
        {"ndash", '-'}, {"mdash", '-'}, {"lsquo", '\''}, {"rsquo", '\''}, {"ldquo", '"'}, {"rdquo", '"'},
    };
    if (name[0] == '#') {
        bool hex = name[1] == 'x' || name[1] == 'X';
        const char *digits = name + (hex ? 2 : 1);
        char *end;
        unsigned long code = strtoul(digits, &end, hex ? 16 : 10);
        return end != digits && !*end && code <= 0x10ffff ? encode_utf8(code, value) : 0;
    }
    for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); ++i) {
        if (strcmp(name, named[i].name) == 0) {
            value[0] = named[i].byte;
            return 1;
        }
    }
    return 0;
}

static const char *attribute(const char *attrs, const char *wanted, size_t *length)
{
    size_t wanted_length = strlen(wanted);
    while (*attrs) {
        while (isspace((unsigned char)*attrs) || *attrs == '/') {
            ++attrs;
        }
        const char *name = attrs;
        while (*attrs && *attrs != '=' && !isspace((unsigned char)*attrs)) {
            ++attrs;
        }
        size_t attr_length = attrs - name;
        while (isspace((unsigned char)*attrs)) {
            ++attrs;
        }
        if (*attrs != '=') {
            continue;
        }
        ++attrs;
        while (isspace((unsigned char)*attrs)) {
            ++attrs;
        }
        char quote = *attrs == '"' || *attrs == '\'' ? *attrs++ : '\0';
        const char *start = attrs;
        while (*attrs && (quote ? *attrs != quote : !isspace((unsigned char)*attrs))) {
            ++attrs;
        }
        size_t size = attrs - start;
        if (quote && *attrs == quote) {
            ++attrs;
        }
        if (attr_length == wanted_length && strncasecmp(name, wanted, attr_length) == 0) {
            *length = size;
            return start;
        }
    }
    *length = 0;
    return NULL;
}

static void start_link(html_reader_t *reader, const char *attrs, bool image)
{
    web_document_t *doc = reader->document;
    if (!image) {
        reader->link = -1;
    }
    unsigned *count = image ? &doc->image_count : &doc->link_count;
    size_t size;
    const char *start = attribute(attrs, image ? "src" : "href", &size);
    if (*count == (image ? WEB_INLINE_IMAGES : WEB_LINK_LIMIT) || !size || size > WEB_URL_LIMIT ||
        *start == '#' || (image && size >= 5 &&
        (strncasecmp(start, "data:", 5) == 0 || strncasecmp(start, "blob:", 5) == 0))) {
        return;
    }
    unsigned index = (*count)++;
    web_link_t *link = image ? &doc->images[index] : &doc->links[index];
    size_t target = 0;
    for (size_t i = 0; i < size; ++i) {
        if (size - i >= 5 && memcmp(start + i, "&amp;", 5) == 0) {
            link->href[target++] = '&';
            i += 4;
        } else {
            link->href[target++] = start[i];
        }
    }
    link->href[target] = '\0';
    if (!image) {
        reader->link = index;
        reader->label_size = 0;
    }
}

static bool class_contains(const char *value, size_t length, const char *token)
{
    size_t token_length = strlen(token);
    for (size_t index = 0; index + token_length <= length; ++index) {
        if ((index == 0 || isspace((unsigned char)value[index - 1])) &&
            memcmp(value + index, token, token_length) == 0 &&
            (index + token_length == length || isspace((unsigned char)value[index + token_length]))) {
            return true;
        }
    }
    return false;
}

static void trim_field(char *text, size_t size)
{
    while (size && (text[size - 1] == ' ' || text[size - 1] == '\n')) {
        --size;
    }
    if (size && (unsigned char)text[size - 1] >= 0x80) {
        size_t lead = size - 1;
        while (lead && ((unsigned char)text[lead] & 0xc0) == 0x80) {
            --lead;
        }
        unsigned char byte = text[lead];
        unsigned bytes = byte >= 0xf0 ? 4 : byte >= 0xe0 ? 3 : byte >= 0xc0 ? 2 : 1;
        if (size - lead < bytes) {
            size = lead;
        }
    }
    text[size] = '\0';
}

static void append_body(html_reader_t *reader, const char *text, size_t size)
{
    web_document_t *doc = reader->document;
    if (size > WEB_BODY_LIMIT - reader->body_size || reader->cache_error) {
        doc->clipped = true;
        return;
    }
    size_t ram = reader->body_size < WEB_BODY_RAM ? WEB_BODY_RAM - reader->body_size : 0;
    if (ram > size) {
        ram = size;
    }
    if (ram) {
        append(doc->body, &reader->body_size, WEB_BODY_RAM, text, ram);
    }
    if (ram == size) {
        return;
    }
    if (!reader->cache) {
        for (unsigned i = 0; i < sizeof(cache_names) / sizeof(cache_names[0]); ++i) {
            if (!(atomic_fetch_or(&cache_slots, 1u << i) & (1u << i))) {
                doc->cache_slot = i + 1;
                reader->cache = storage_open(cache_names[i], "wb");
                break;
            }
        }
    }
    if (reader->cache && fwrite(text + ram, 1, size - ram, reader->cache) == size - ram) {
        reader->body_size += size - ram;
    } else {
        reader->cache_error = true;
        doc->clipped = true;
    }
}

static void flush_block(html_reader_t *reader, bool end)
{
    web_document_t *doc = reader->document;
    size_t size = reader->block_size;
    if (end) {
        while (size && reader->block[size - 1] == ' ') {
            --size;
        }
    }
    if (size) {
        if (reader->fallback_size + size + 1 < sizeof(reader->fallback)) {
            append(reader->fallback, &reader->fallback_size, sizeof(reader->fallback) - 1, reader->block, size);
            if (end) {
                append(reader->fallback, &reader->fallback_size, sizeof(reader->fallback) - 1, "\n", 1);
            }
        }
        bool prose = reader->block_links_text * 5 <= size * 3 &&
                     (reader->word_block || (size >= 42 && size > reader->block_markup * 2));
        bool keep = reader->continuation || reader->plain || reader->heading ||
                    (reader->primary_depth && (reader->word_block || reader->list_item ||
                     reader->block_links_text * 5 <= size * 3)) ||
                    prose || (reader->list_item && reader->block_links_text < size);
        if (keep) {
            if (reader->heading && !reader->continuation) {
                append_body(reader, "\x01", 1);
            } else if (reader->list_item && !reader->continuation) {
                append_body(reader, "- ", 2);
            }
            append_body(reader, reader->block, size);
            if (end) {
                append_body(reader, "\n", 1);
            }
        } else {
            doc->link_count = reader->block_links;
            doc->image_count = reader->block_images;
            reader->link = -1;
        }
        reader->continuation = keep && !end;
    } else if (end && reader->continuation) {
        append_body(reader, "\n", 1);
        reader->continuation = false;
    }
    reader->block_size = reader->block_links_text = reader->block_markup = 0;
    reader->block_links = doc->link_count;
    reader->block_images = doc->image_count;
}

void html_reader_abort(html_reader_t *reader)
{
    if (reader->cache) {
        if (fclose(reader->cache)) {
            reader->cache_error = true;
        }
        reader->cache = NULL;
    }
}

void html_reader_finish(html_reader_t *reader)
{
    web_document_t *doc = reader->document;
    if (doc) {
        flush_block(reader, true);
        if (!reader->body_size && reader->fallback_size) {
            trim_field(reader->fallback, reader->fallback_size);
            append_body(reader, reader->fallback, strlen(reader->fallback));
        }
        html_reader_abort(reader);
        if (reader->cache_error) {
            release_cache(doc);
            reader->body_size = strlen(doc->body);
            doc->clipped = true;
        }
        if (reader->body_size <= WEB_BODY_RAM) {
            trim_field(doc->body, reader->body_size);
            reader->body_size = strlen(doc->body);
        }
        doc->text_size = reader->body_size;
        trim_field(doc->title, reader->title_size);
    }
}

static void search_tag(html_reader_t *reader, const char *tag, const char *attrs, bool closing)
{
    web_search_results_t *results = reader->search;
    if (strcmp(tag, "form") == 0) {
        reader->in_form = !closing;
        if (!closing) {
            size_t length;
            const char *action = attribute(attrs, "action", &length);
            for (size_t index = 0; index + 7 <= length; ++index) {
                if (memcmp(action + index, "anomaly", 7) == 0) {
                    results->blocked = true;
                }
            }
        }
        return;
    }
    if (strcmp(tag, "select") == 0) {
        reader->in_select = !closing;
        return;
    }
    if (reader->in_form || reader->in_select || results->count >= WEB_SEARCH_LIMIT) {
        return;
    }
    web_search_result_t *item = &results->items[results->count];
    if (closing) {
        if (reader->capture == CAPTURE_TITLE && strcmp(tag, "a") == 0) {
            trim_field(item->title, reader->title_size);
            reader->capture = CAPTURE_NONE;
        } else if (reader->capture == CAPTURE_SNIPPET && strcmp(tag, "td") == 0) {
            trim_field(item->snippet, reader->body_size);
            if (item->title[0] && item->snippet[0] && item->url[0]) {
                ++results->count;
            }
            reader->capture = CAPTURE_NONE;
        }
        return;
    }
    size_t length;
    const char *class = attribute(attrs, "class", &length);
    if (class_contains(class, length, "anomaly-modal") || class_contains(class, length, "challenge-form")) {
        results->blocked = true;
    }
    if (strcmp(tag, "a") == 0 && class_contains(class, length, "result-link")) {
        const char *href = attribute(attrs, "href", &length);
        *item = (web_search_result_t){0};
        reader->title_size = reader->body_size = 0;
        reader->capture = !reader->overflow && href && web_result_url(href, length, item->url) ?
                          CAPTURE_TITLE : CAPTURE_NONE;
    } else if (strcmp(tag, "td") == 0 && item->title[0] && !item->snippet[0] &&
               class_contains(class, length, "result-snippet")) {
        reader->capture = CAPTURE_SNIPPET;
    }
}

static void wiki_search_tag(html_reader_t *reader, const char *tag, const char *attrs, bool closing)
{
    web_search_results_t *results = reader->search;
    if (results->count == WEB_SEARCH_LIMIT) {
        return;
    }
    web_search_result_t *item = &results->items[results->count];
    bool div = !strcmp(tag, "div");
    bool link = !strcmp(tag, "a");
    if (closing) {
        if (reader->capture == CAPTURE_TITLE && link) {
            trim_field(item->title, reader->title_size);
            reader->capture = CAPTURE_NONE;
        } else if (div && reader->wiki_search_depth && !--reader->wiki_search_depth &&
                   reader->capture == CAPTURE_SNIPPET) {
            trim_field(item->snippet, reader->body_size);
            reader->capture = CAPTURE_NONE;
        }
        if (!strcmp(tag, "li") && item->url[0] && item->title[0]) {
            ++results->count;
            reader->capture = CAPTURE_NONE;
            reader->wiki_search_depth = 0;
        }
        return;
    }
    size_t length;
    const char *class = attribute(attrs, "class", &length);
    if (div && class_contains(class, length, "mw-search-result-heading")) {
        *item = (web_search_result_t){0};
        reader->title_size = reader->body_size = 0;
        reader->wiki_search_depth = 1;
    } else if (div && class_contains(class, length, "searchresult") && item->title[0]) {
        reader->capture = CAPTURE_SNIPPET;
        reader->wiki_search_depth = 1;
    } else if (div && reader->wiki_search_depth) {
        ++reader->wiki_search_depth;
    } else if (link && reader->wiki_search_depth && !item->url[0]) {
        const char *href = attribute(attrs, "href", &length);
        if (length >= 6 && length <= WEB_URL_LIMIT && !strncmp(href, "/wiki/", 6)) {
            memcpy(item->url, href, length);
            item->url[length] = '\0';
            reader->capture = CAPTURE_TITLE;
        }
    }
}

static bool matches_attr(const char *value, size_t length, const char *phrase)
{
    size_t size = strlen(phrase);
    for (size_t i = 0; i + size <= length; ++i) {
        if ((!i || !isalnum((unsigned char)value[i - 1])) &&
            (i + size == length || !isalnum((unsigned char)value[i + size])) &&
            !strncasecmp(value + i, phrase, size)) {
            return true;
        }
    }
    return false;
}

static bool any_attr(const char *attrs, const char *const words[], size_t count)
{
    size_t size[5];
    const char *value[] = {attribute(attrs, "id", &size[0]), attribute(attrs, "class", &size[1]),
                           attribute(attrs, "role", &size[2]), attribute(attrs, "name", &size[3]),
                           attribute(attrs, "data-container", &size[4])};
    for (unsigned i = 0; i < sizeof(value) / sizeof(value[0]); ++i) {
        for (size_t j = 0; j < count; ++j) {
            if (matches_attr(value[i], size[i], words[j])) {
                return true;
            }
        }
    }
    return false;
}

static bool chrome_tag(const html_reader_t *reader, const char *tag, const char *attrs)
{
    static const char *const chrome[] = {
        "ads", "ad", "advert", "advertisement", "advertising", "adslot", "cookie", "consent",
        "breadcrumb", "sidebar", "navigation", "navbar", "menubar", "masthead", "site-header", "site-footer",
        "banner", "contentinfo", "complementary", "dialog", "modal", "newsletter", "paywall",
        "sign-in", "signin", "login", "subscribe", "subscription", "recommended", "recommendation",
        "recommendations", "related", "most-viewed", "social", "sharing", "share", "sharebutton",
        "discussionmeta", "comments", "pagination",
        "skip-link", "skip-to-content", "screen-reader", "visually-hidden", "sr-only",
    };
    static const char *const wiki[] = {
        "p-lang", "mw-portlet-lang", "interlanguage-link", "mw-interlanguage-selector",
        "langlinks", "language-selector", "language-switcher", "uls-language-list",
        "reference", "references", "reflist", "refbegin", "mw-ref", "mw-editsection", "mw-jump-link",
        "vector-page-tools", "vector-language", "navbox", "catlinks", "mw-normal-catlinks",
        "toc", "toclimit", "hatnote", "sistersitebox", "authority-control", "portalbox",
        "shortdescription", "metadata", "mw-indicators", "mw-empty-elt", "noprint",
    };
    size_t length;
    const char *hidden = attribute(attrs, "aria-hidden", &length);
    return !strcmp(tag, "nav") || !strcmp(tag, "form") || !strcmp(tag, "select") ||
           !strcmp(tag, "aside") || !strcmp(tag, "footer") || !strcmp(tag, "button") ||
           (!strcmp(tag, "header") && !reader->primary_depth) ||
           (length == 4 && !strncasecmp(hidden, "true", length)) ||
           any_attr(attrs, chrome, sizeof(chrome) / sizeof(chrome[0])) ||
           (reader->wikipedia && any_attr(attrs, wiki, sizeof(wiki) / sizeof(wiki[0])));
}

static bool wiki_end_section(const char *attrs)
{
    static const char *const ids[] = {"See_also", "References", "Notes", "Citations", "Sources",
                                     "Further_reading", "External_links", "같이_보기", "각주", "외부_링크", "참고_문헌"};
    size_t length;
    const char *id = attribute(attrs, "id", &length);
    for (unsigned i = 0; id && i < sizeof(ids) / sizeof(ids[0]); ++i) {
        if (length == strlen(ids[i]) && !strncasecmp(id, ids[i], length)) {
            return true;
        }
    }
    return false;
}

static bool country_label(const char *text, size_t size)
{
    while (size && (text[size - 1] == ' ' || text[size - 1] == ':')) {
        --size;
    }
    return (size == sizeof("국가") - 1 && !memcmp(text, "국가", size)) ||
           (size == sizeof("Country") - 1 && !strncasecmp(text, "Country", size));
}

static bool wiki_infobox_tag(html_reader_t *reader, const char *tag, const char *attrs,
                            bool closing, bool row, bool cell)
{
    if (!reader->wikipedia || (!reader->skip_country_row && !body_visible(reader))) {
        return false;
    }
    if (!strcmp(tag, "table")) {
        if (reader->infobox_depth) {
            reader->infobox_depth += closing ? -1 : 1;
        } else if (!closing) {
            size_t length;
            const char *class = attribute(attrs, "class", &length);
            if (class_contains(class, length, "infobox")) {
                reader->infobox_depth = 1;
            }
        }
    }
    if (reader->skip_country_row) {
        if (reader->infobox_depth && !(row && reader->infobox_depth == 1)) {
            return true;
        }
        reader->skip_country_row = false;
        reader->row_has_cell = false;
        reader->word_block = false;
    }
    if (row || !reader->infobox_depth) {
        reader->infobox_label = false;
    }
    if (!cell || reader->infobox_depth != 1) {
        return false;
    }
    if (reader->infobox_label && country_label(reader->block, reader->block_size)) {
        reader->document->link_count = reader->block_links;
        reader->document->image_count = reader->block_images;
        reader->block_size = reader->block_links_text = reader->block_markup = 0;
        reader->link = -1;
        reader->in_link = false;
        reader->infobox_label = false;
        reader->skip_country_row = true;
        return true;
    }
    reader->infobox_label = !closing && !reader->row_has_cell;
    return false;
}

static void enter_primary(html_reader_t *reader, const char *tag)
{
    strcpy(reader->primary, tag);
    reader->primary_depth = 1;
    reader->section_skip = false;
    reader->infobox_depth = 0;
    reader->infobox_label = reader->skip_country_row = false;
    html_reader_abort(reader);
    release_cache(reader->document);
    reader->cache_error = false;
    reader->body_size = reader->block_size = reader->block_links_text = 0;
    reader->block_links = reader->block_images = reader->block_markup = 0;
    reader->heading = reader->list_item = reader->word_block = reader->continuation = false;
    reader->document->body[0] = '\0';
    reader->document->clipped = false;
    reader->document->link_count = reader->document->image_count = 0;
    reader->link = -1;
    reader->in_link = false;
}

static void tag_end(html_reader_t *reader)
{
    reader->tag[reader->tag_size] = '\0';
    const char *name = reader->tag;
    bool closing = *name == '/';
    name += closing;
    size_t size = strcspn(name, " /\t\r\n");
    if (!size || size > 16) {
        return;
    }
    char tag[17];
    for (size_t i = 0; i < size; ++i) {
        tag[i] = tolower((unsigned char)name[i]);
    }
    tag[size] = '\0';
    if (!strcmp(tag, "html")) {
        return;
    }
    if (reader->suppress[0]) {
        if (closing && strcmp(tag, reader->suppress) == 0) {
            reader->suppress[0] = '\0';
        }
        return;
    }
    if (strcmp(tag, "script") == 0 || strcmp(tag, "style") == 0 || strcmp(tag, "noscript") == 0 ||
        strcmp(tag, "svg") == 0 || strcmp(tag, "iframe") == 0 || strcmp(tag, "template") == 0) {
        if (!closing) {
            strcpy(reader->suppress, tag);
        }
    } else if (reader->search) {
        if (reader->wikipedia) {
            wiki_search_tag(reader, tag, name + size, closing);
        } else {
            search_tag(reader, tag, name + size, closing);
        }
    } else if (reader->chrome_depth) {
        if (!strcmp(tag, reader->chrome)) {
            reader->chrome_depth += closing ? -1 : 1;
        }
    } else if (strcmp(tag, "head") == 0) {
        reader->head = !closing;
    } else if (strcmp(tag, "body") == 0 && !closing) {
        reader->head = false;
        reader->title = false;
    } else if (strcmp(tag, "title") == 0) {
        reader->title = !closing;
    } else if (!reader->head && !reader->title) {
        const char *attrs = name + size;
        bool heading = size == 2 && tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6';
        bool paragraph = !strcmp(tag, "p") || !strcmp(tag, "pre") || !strcmp(tag, "blockquote");
        bool list = !strcmp(tag, "li") || !strcmp(tag, "dt") || !strcmp(tag, "dd");
        bool row = !strcmp(tag, "tr");
        bool cell = !strcmp(tag, "td") || !strcmp(tag, "th");
        bool boundary = heading || paragraph || list || row || !strcmp(tag, "div") ||
                        !strcmp(tag, "section") || !strcmp(tag, "br") || !strcmp(tag, "article");
        static const char *const void_tags = "|area|base|br|col|embed|hr|img|input|link|meta|param|source|track|wbr|";
        char needle[20];
        snprintf(needle, sizeof(needle), "|%s|", tag);
        bool void_tag = strstr(void_tags, needle) || (reader->tag_size && reader->tag[reader->tag_size - 1] == '/');
        if (!closing && chrome_tag(reader, tag, attrs)) {
            if (!void_tag) {
                strcpy(reader->chrome, tag);
                reader->chrome_depth = 1;
            }
            return;
        }
        if (reader->primary_depth && !strcmp(reader->primary, tag)) {
            if (closing && reader->primary_depth == 1) {
                flush_block(reader, true);
            }
            reader->primary_depth += closing ? -1 : 1;
        } else if (!closing && reader->primary_depth && strcmp(reader->primary, "article") &&
                   !strcmp(tag, "article") && reader->body_size < 512) {
            enter_primary(reader, tag);
        } else if (!closing && !reader->primary[0]) {
            size_t length;
            const char *role = attribute(attrs, "role", &length);
            bool main = length == 4 && !strncasecmp(role, "main", length);
            if (!strcmp(tag, "main") || !strcmp(tag, "article") ||
                (main && (!strcmp(tag, "div") || !strcmp(tag, "section")))) {
                enter_primary(reader, tag);
            }
        }
        if (reader->wikipedia && !closing && (heading || (reader->heading && !strcmp(tag, "span")))) {
            if (heading && tag[1] <= '2') {
                reader->section_skip = false;
            }
            reader->section_skip |= wiki_end_section(attrs);
            if (reader->section_skip) {
                reader->block_size = 0;
            }
        }
        if (wiki_infobox_tag(reader, tag, attrs, closing, row, cell) || !body_visible(reader)) {
            return;
        }
        if (boundary) {
            space(reader, '\n');
            if (heading || paragraph || list || row) {
                reader->heading = heading && !closing;
                reader->list_item = list && !closing;
                reader->word_block = (paragraph || row) && !closing;
            }
            if (row) {
                reader->row_has_cell = false;
            }
        } else {
            ++reader->block_markup;
        }
        if (cell && !closing) {
            if (reader->row_has_cell && reader->block_size) {
                space(reader, ' ');
                text_bytes(reader, "| ", 2);
            }
            reader->word_block = true;
            reader->row_has_cell = true;
        } else if (!strcmp(tag, "a")) {
            reader->link = -1;
            reader->in_link = !closing;
            if (!closing && !reader->overflow) {
                start_link(reader, attrs, false);
            }
        } else if (!closing && !reader->overflow && !strcmp(tag, "img")) {
            start_link(reader, attrs, true);
        }
    }
}

void html_reader_init(html_reader_t *reader, web_document_t *document)
{
    *reader = (html_reader_t){.document = document, .link = -1};
}

void html_search_init(html_reader_t *reader, web_search_results_t *results)
{
    *reader = (html_reader_t){.search = results, .link = -1};
}

void html_search_wikipedia(html_reader_t *reader)
{
    reader->wikipedia = true;
}

static void html_byte(html_reader_t *reader, char byte)
{
    if (reader->comment) {
        if (byte == '>' && reader->comment_dashes >= 2) {
            reader->comment = false;
        }
        reader->comment_dashes = byte == '-' ? reader->comment_dashes + 1 : 0;
        return;
    }
    if (reader->markup) {
        // A new '<' in raw script data may start its closing tag after an expression like x < y.
        if (reader->suppress[0] && byte == '<') {
            reader->tag_size = 0;
            reader->quote = '\0';
            reader->overflow = false;
            return;
        }
        if (!reader->quote && byte == '>') {
            tag_end(reader);
            reader->markup = false;
            return;
        }
        if (!reader->quote && (byte == '\'' || byte == '"')) {
            reader->quote = byte;
        } else if (byte == reader->quote) {
            reader->quote = '\0';
        }
        if (reader->tag_size < sizeof(reader->tag) - 1) {
            reader->tag[reader->tag_size++] = byte;
            if (reader->tag_size == 3 && memcmp(reader->tag, "!--", 3) == 0 && !reader->suppress[0]) {
                reader->comment = true;
                reader->comment_dashes = 0;
                reader->markup = false;
            }
        } else {
            reader->overflow = true;
        }
        return;
    }
    if (reader->entity_size) {
        if (byte == ';') {
            reader->entity[reader->entity_size] = '\0';
            char value[4];
            size_t count = decode_entity(reader->entity + 1, value);
            if (count == 1 && value[0] == ' ') {
                space(reader, ' ');
            } else if (count) {
                text_bytes(reader, value, count);
            } else {
                text_bytes(reader, reader->entity, reader->entity_size);
                text_bytes(reader, &byte, 1);
            }
            reader->entity_size = 0;
            return;
        }
        if ((isalnum((unsigned char)byte) || byte == '#') && reader->entity_size < sizeof(reader->entity) - 1) {
            reader->entity[reader->entity_size++] = byte;
            return;
        }
        text_bytes(reader, reader->entity, reader->entity_size);
        reader->entity_size = 0;
    }
    if (byte == '<') {
        reader->markup = true;
        reader->quote = '\0';
        reader->tag_size = 0;
        reader->overflow = false;
    } else if (byte == '&' && !reader->suppress[0]) {
        reader->entity[0] = byte;
        reader->entity_size = 1;
    } else if (isspace((unsigned char)byte)) {
        space(reader, ' ');
    } else if ((unsigned char)byte >= 32) {
        text_bytes(reader, &byte, 1);
    }
}

void html_reader_read(html_reader_t *reader, const char *bytes, size_t size, bool plain)
{
    reader->plain = plain;
    for (size_t i = 0; i < size; ++i) {
        char byte = bytes[i];
        if (!plain) {
            html_byte(reader, byte);
        } else if (byte == '\n') {
            space(reader, '\n');
        } else if ((unsigned char)byte >= 32) {
            text_bytes(reader, &byte, 1);
        }
    }
}
