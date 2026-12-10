#include "web_document.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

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
    web_document_t *doc = reader->document;
    if (reader->title) {
        append(doc->title, &reader->title_size, WEB_TITLE_LIMIT, bytes, size);
    } else if (!reader->head && !reader->suppress[0]) {
        if (size > WEB_BODY_LIMIT - reader->body_size) {
            doc->clipped = true;
        }
        append(doc->body, &reader->body_size, WEB_BODY_LIMIT, bytes, size);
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
    const char *value = reader->title ? reader->document->title : reader->document->body;
    size_t length = reader->title ? reader->title_size : reader->body_size;
    if (!length || value[length - 1] == '\n') {
        return;
    }
    if (value[length - 1] == ' ') {
        if (byte == '\n') {
            reader->document->body[length - 1] = '\n';
        }
        return;
    }
    text_bytes(reader, &byte, 1);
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

static void start_link(html_reader_t *reader, const char *attrs, bool image)
{
    web_document_t *doc = reader->document;
    if (!image) {
        reader->link = -1;
    }
    unsigned *count = image ? &doc->image_count : &doc->link_count;
    if (*count == (image ? WEB_INLINE_IMAGES : WEB_LINK_LIMIT)) {
        return;
    }
    while (*attrs) {
        while (isspace((unsigned char)*attrs) || *attrs == '/') {
            ++attrs;
        }
        const char *name = attrs;
        while (*attrs && *attrs != '=' && !isspace((unsigned char)*attrs)) {
            ++attrs;
        }
        size_t attr_length = attrs - name;
        bool href = image ? attr_length == 3 && strncasecmp(name, "src", 3) == 0 :
                            attr_length == 4 && strncasecmp(name, "href", 4) == 0;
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
        if (!href || !size || size > WEB_URL_LIMIT || *start == '#') {
            continue;
        }
        if (image && ((size >= 5 && strncasecmp(start, "data:", 5) == 0) ||
                      (size >= 5 && strncasecmp(start, "blob:", 5) == 0))) {
            continue;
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
        return;
    }
}

static void tag_end(html_reader_t *reader)
{
    reader->tag[reader->tag_size] = '\0';
    const char *name = reader->tag;
    bool closing = *name == '/';
    name += closing;
    size_t size = strcspn(name, " /\t\r\n");
    if (!size || size > 8) {
        return;
    }
    char tag[9];
    for (size_t i = 0; i < size; ++i) {
        tag[i] = tolower((unsigned char)name[i]);
    }
    tag[size] = '\0';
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
    } else if (strcmp(tag, "head") == 0) {
        reader->head = !closing;
    } else if (strcmp(tag, "body") == 0 && !closing) {
        reader->head = false;
        reader->title = false;
    } else if (strcmp(tag, "title") == 0) {
        reader->title = !closing;
    } else if (!reader->head && strcmp(tag, "a") == 0) {
        if (closing) {
            reader->link = -1;
        } else if (!reader->overflow) {
            start_link(reader, name + size, false);
        }
    } else if (!reader->head && !closing && !reader->overflow && strcmp(tag, "img") == 0) {
        start_link(reader, name + size, true);
    } else if (!reader->title && (strcmp(tag, "p") == 0 || strcmp(tag, "div") == 0 ||
               strcmp(tag, "br") == 0 || strcmp(tag, "li") == 0 || strcmp(tag, "tr") == 0 ||
               (size == 2 && tag[0] == 'h' && tag[1] >= '1' && tag[1] <= '6'))) {
        space(reader, '\n');
    }
}

void html_reader_init(html_reader_t *reader, web_document_t *document)
{
    *reader = (html_reader_t){.document = document, .link = -1};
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
    for (size_t i = 0; i < size; ++i) {
        char byte = bytes[i];
        if (!plain) {
            html_byte(reader, byte);
        } else if (byte == '\n' || (unsigned char)byte >= 32) {
            text_bytes(reader, &byte, 1);
        }
    }
}
