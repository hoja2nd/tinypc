#include "web_fetch.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http_parser.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "mbedtls/x509.h"
#include "system_clock.h"
#include "wifi_service.h"

enum { SEARCH_BYTES = 128 * 1024, RECEIVE_LIMIT = 512 * 1024, REDIRECT_LIMIT = 3,
       REQUEST_MS = 16000, CONNECT_MS = 8000, CHUNK = 1024 };

static bool parse_limited(const char *url, struct http_parser_url *parts, size_t limit)
{
    size_t length = strlen(url);
    if (length > limit || strchr(url, '#') || (strncasecmp(url, "https://", 8) && strncasecmp(url, "http://", 7))) {
        return false;
    }
    for (const unsigned char *byte = (const unsigned char *)url; *byte; ++byte) {
        if (*byte <= 32 || *byte >= 127 || *byte == '\\') {
            return false;
        }
    }
    http_parser_url_init(parts);
    if (http_parser_parse_url(url, length, 0, parts) != 0 || !(parts->field_set & (1 << UF_HOST)) ||
        (parts->field_set & (1 << UF_USERINFO)) || ((parts->field_set & (1 << UF_PORT)) && !parts->port)) {
        return false;
    }
    const char *host = url + parts->field_data[UF_HOST].off;
    size_t host_length = parts->field_data[UF_HOST].len;
    if (host > url && host[-1] == '[') {
        char literal[INET6_ADDRSTRLEN];
        struct in6_addr ipv6;
        if (host_length >= sizeof(literal)) {
            return false;
        }
        memcpy(literal, host, host_length);
        literal[host_length] = '\0';
        return inet_pton(AF_INET6, literal, &ipv6) == 1;
    }
    for (size_t index = 0; index < host_length; ++index) {
        if (!(isalnum((unsigned char)host[index]) || host[index] == '.' || host[index] == '-')) {
            return false;
        }
    }
    return true;
}

static bool parse_url(const char *url, struct http_parser_url *parts)
{
    return parse_limited(url, parts, WEB_URL_LIMIT);
}

static void normalize_path(char *path)
{
    size_t read = 0;
    size_t write = 0;
    while (path[read] == '/') {
        size_t length = strcspn(path + read + 1, "/?");
        bool at_end = path[read + length + 1] != '/';
        const char *segment = path + read + 1;
        if (length == 2 && segment[0] == '.' && segment[1] == '.') {
            while (write && path[write - 1] != '/') {
                --write;
            }
            if (write) {
                --write;
            }
            if (at_end) {
                path[write++] = '/';
            }
        } else if (length != 1 || segment[0] != '.') {
            memmove(path + write, path + read, length + 1);
            write += length + 1;
        } else if (at_end) {
            path[write++] = '/';
        }
        read += length + 1;
    }
    memmove(path + write, path + read, strlen(path + read) + 1);
}

bool web_resolve(const char *base, const char *target, char address[WEB_URL_LIMIT + 1])
{
    struct http_parser_url parts;
    size_t plain = strcspn(target, "#");
    if (!plain || plain > WEB_URL_LIMIT) {
        return false;
    }
    size_t scheme = strcspn(target, ":/?#");
    int size;
    if (target[scheme] == ':') {
        size = snprintf(address, WEB_URL_LIMIT + 1, "%.*s", (int)plain, target);
    } else if (!base) {
        size = snprintf(address, WEB_URL_LIMIT + 1, "https://%.*s", (int)plain, target);
    } else if (!parse_url(base, &parts)) {
        return false;
    } else if (target[0] == '/' && target[1] == '/') {
        size = snprintf(address, WEB_URL_LIMIT + 1, "%.*s:%.*s", parts.field_data[UF_SCHEMA].len, base, (int)plain, target);
    } else {
        size_t authority = strcspn(strstr(base, "://") + 3, "/?#") + parts.field_data[UF_SCHEMA].len + 3;
        size_t prefix = authority;
        const char *slash = "/";
        if (parts.field_set & (1 << UF_PATH)) {
            if (target[0] == '?') {
                prefix = parts.field_data[UF_PATH].off + parts.field_data[UF_PATH].len;
                slash = "";
            } else if (target[0] != '/') {
                prefix = parts.field_data[UF_PATH].off + parts.field_data[UF_PATH].len;
                while (prefix > authority && base[prefix - 1] != '/') {
                    --prefix;
                }
                slash = "";
            }
        }
        if (target[0] == '/') {
            slash = "";
        }
        size = snprintf(address, WEB_URL_LIMIT + 1, "%.*s%s%.*s", (int)prefix, base, slash, (int)plain, target);
    }
    if (size < 0 || size > WEB_URL_LIMIT || !parse_url(address, &parts)) {
        return false;
    }
    if (parts.field_set & (1 << UF_PATH)) {
        normalize_path(address + parts.field_data[UF_PATH].off);
    }
    return true;
}

bool web_query_url(const char *prefix, const char *query, char address[WEB_URL_LIMIT + 1])
{
    static const char hex[] = "0123456789ABCDEF";
    if (!*query || strlen(prefix) > WEB_URL_LIMIT) {
        return false;
    }
    strcpy(address, prefix);
    size_t length = strlen(prefix);
    for (const unsigned char *value = (const unsigned char *)query; *value; ++value) {
        unsigned char byte = *value;
        bool ordinary = isalnum(byte) || strchr("-._~", byte) != NULL;
        if (length + (ordinary ? 1 : 3) > WEB_URL_LIMIT) {
            return false;
        }
        if (ordinary) {
            address[length++] = byte;
        } else {
            address[length++] = '%';
            address[length++] = hex[byte >> 4];
            address[length++] = hex[byte & 15];
        }
    }
    address[length] = '\0';
    return true;
}

bool web_search_url(const char *query, char address[WEB_URL_LIMIT + 1])
{
    return web_query_url("https://lite.duckduckgo.com/lite/?kl=kr-kr&q=", query, address);
}

web_site_t web_search_site(const char *address)
{
    struct http_parser_url parts;
    if (!parse_url(address, &parts) || (parts.field_set & (1 << UF_QUERY)) ||
        (parts.port && parts.port != 443 && parts.port != 80)) {
        return WEB_SITE_NONE;
    }
    const char *host = address + parts.field_data[UF_HOST].off;
    unsigned length = parts.field_data[UF_HOST].len;
    const char *path = parts.field_set & (1 << UF_PATH) ? address + parts.field_data[UF_PATH].off : "/";
    if (((length == 17 && !strncasecmp(host, "www.wikipedia.org", length)) ||
         (length == 13 && !strncasecmp(host, "wikipedia.org", length))) && !strcmp(path, "/")) {
        return WEB_SITE_WIKIPEDIA;
    }
    if (length == 19 && !strncasecmp(host, "lite.duckduckgo.com", length) &&
        (!strcmp(path, "/") || !strcmp(path, "/lite") || !strcmp(path, "/lite/"))) {
        return WEB_SITE_DDG;
    }
    return WEB_SITE_NONE;
}

bool web_site_search_url(web_site_t site, const char *query, char address[WEB_URL_LIMIT + 1])
{
    if (site == WEB_SITE_WIKIPEDIA) {
        return web_query_url("https://ko.wikipedia.org/w/index.php?fulltext=1&search=", query, address);
    }
    return site == WEB_SITE_DDG && web_search_url(query, address);
}

static bool wiki_host(const char *address)
{
    struct http_parser_url parts;
    if (!parse_url(address, &parts)) {
        return false;
    }
    const char suffix[] = ".wikipedia.org";
    unsigned length = parts.field_data[UF_HOST].len;
    return length > sizeof(suffix) - 1 &&
           !strncasecmp(address + parts.field_data[UF_HOST].off + length - sizeof(suffix) + 1, suffix, sizeof(suffix) - 1);
}

static int hex_digit(unsigned char byte)
{
    if (byte >= '0' && byte <= '9') {
        return byte - '0';
    }
    byte = tolower(byte);
    return byte >= 'a' && byte <= 'f' ? byte - 'a' + 10 : -1;
}

bool web_result_url(const char *href, size_t length, char address[WEB_URL_LIMIT + 1])
{
    static const char *const wrappers[] = {
        "/l/?", "//duckduckgo.com/l/?", "https://duckduckgo.com/l/?", "http://duckduckgo.com/l/?",
        "//lite.duckduckgo.com/l/?", "https://lite.duckduckgo.com/l/?",
    };
    char url[WEB_URL_LIMIT + 1];
    bool redirect_link = false;
    for (unsigned i = 0; i < sizeof(wrappers) / sizeof(wrappers[0]); ++i) {
        size_t prefix = strlen(wrappers[i]);
        if (length >= prefix && strncasecmp(href, wrappers[i], prefix) == 0) {
            href += prefix;
            length -= prefix;
            redirect_link = true;
            break;
        }
    }
    if (redirect_link) {
        while (length && (length < 5 || memcmp(href, "uddg=", 5) != 0)) {
            const char *separator = memchr(href, '&', length);
            if (!separator) {
                return false;
            }
            size_t consumed = separator - href + 1;
            href += consumed;
            length -= consumed;
            if (length >= 4 && memcmp(href, "amp;", 4) == 0) {
                href += 4;
                length -= 4;
            }
        }
        if (length <= 5) {
            return false;
        }
        href += 5;
        length -= 5;
        const char *end = memchr(href, '&', length);
        if (end) {
            length = end - href;
        }
    }
    size_t used = 0;
    for (size_t index = 0; index < length; ++index) {
        unsigned char byte = href[index];
        if (redirect_link && byte == '%') {
            if (index + 2 >= length) {
                return false;
            }
            int high = hex_digit(href[index + 1]), low = hex_digit(href[index + 2]);
            if (high < 0 || low < 0) {
                return false;
            }
            byte = (high << 4) | low;
            index += 2;
        } else if (!redirect_link && length - index >= 5 && memcmp(href + index, "&amp;", 5) == 0) {
            byte = '&';
            index += 4;
        }
        if (used == WEB_URL_LIMIT || byte <= 32 || byte >= 127) {
            return false;
        }
        url[used++] = byte;
    }
    url[used] = '\0';
    if (strncasecmp(url, "http://", 7) == 0 || strncasecmp(url, "https://", 8) == 0) {
        return web_resolve(NULL, url, address);
    }
    return !redirect_link && url[0] == '/' && url[1] == '/' &&
           web_resolve("https://lite.duckduckgo.com/lite/", url, address);
}

typedef struct {
    html_reader_t html;
    char *json;
    bool json_type;
    char field[25];
    char value[WEB_URL_LIMIT + 1];
    char location[WEB_URL_LIMIT + 1];
    size_t field_size;
    size_t value_size;
    size_t body_bytes;
    unsigned status;
    const char *error;
    uint8_t *encoded;
    size_t capacity;
    web_image_format_t format;
    bool in_value;
    bool long_value;
    bool plain;
    bool done;
} response_t;

static size_t receive_limit(const response_t *response)
{
    if (response->json) return response->capacity;
    return response->html.search && !response->html.wikipedia ? SEARCH_BYTES : RECEIVE_LIMIT;
}

static void store_header(response_t *response)
{
    response->field[response->field_size] = '\0';
    response->value[response->value_size] = '\0';
    char *value = response->value;
    while (isspace((unsigned char)*value)) {
        ++value;
    }
    size_t length = strlen(value);
    while (length && isspace((unsigned char)value[length - 1])) {
        value[--length] = '\0';
    }
    if (strcasecmp(response->field, "location") == 0 && !response->long_value) {
        strcpy(response->location, value);
    } else if (strcasecmp(response->field, "content-encoding") == 0 && strcasecmp(value, "identity") != 0) {
        response->error = "Compressed content unsupported";
    } else if (strcasecmp(response->field, "content-type") == 0) {
        size_t type = strcspn(value, "; ");
        if (response->json) {
            response->json_type = type == 16 && !strncasecmp(value, "application/json", type);
            return;
        }
        response->plain = type == 10 && strncasecmp(value, "text/plain", type) == 0;
        bool html = type == 9 && strncasecmp(value, "text/html", type) == 0;
        if (type == 10 && strncasecmp(value, "image/jpeg", type) == 0) {
            response->format = WEB_IMAGE_JPEG;
        } else if (type == 9 && strncasecmp(value, "image/png", type) == 0) {
            response->format = WEB_IMAGE_PNG;
        } else if (!html && !response->plain) {
            response->error = "Content type unsupported";
        } else {
            const char *charset = strcasestr(value, "charset=");
            if (charset) {
                charset += 8;
                charset += *charset == '"' || *charset == '\'';
                if (strncasecmp(charset, "utf-8", 5) && strncasecmp(charset, "us-ascii", 8)) {
                    response->error = "Page character encoding unsupported";
                }
            }
        }
    }
}

static int header_field(http_parser *parser, const char *data, size_t length)
{
    response_t *response = parser->data;
    if (response->in_value) {
        store_header(response);
        response->field_size = 0;
        response->in_value = false;
    }
    size_t copy = sizeof(response->field) - 1 - response->field_size;
    copy = copy < length ? copy : length;
    memcpy(response->field + response->field_size, data, copy);
    response->field_size += copy;
    return 0;
}

static int header_value(http_parser *parser, const char *data, size_t length)
{
    response_t *response = parser->data;
    if (!response->in_value) {
        response->in_value = true;
        response->value_size = 0;
        response->long_value = false;
    }
    size_t copy = sizeof(response->value) - 1 - response->value_size;
    copy = copy < length ? copy : length;
    memcpy(response->value + response->value_size, data, copy);
    response->value_size += copy;
    response->long_value |= copy != length;
    return 0;
}

static bool redirect(unsigned status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

static int headers_done(http_parser *parser)
{
    response_t *response = parser->data;
    if (response->in_value) {
        store_header(response);
    }
    response->status = parser->status_code;
    if (response->json && response->status >= 200 && !response->json_type)
        response->error = "Expected JSON";
    if (response->html.search && (response->plain || response->format)) {
        response->error = "Search response is not HTML";
    }
    if (response->html.search && (response->status == 202 || response->status == 403 ||
                                 response->status == 429 || response->status == 503)) {
        response->error = response->html.wikipedia ? "Wikipedia restricted access" : "DuckDuckGo restricted access";
    }
    if (response->format && parser->content_length != UINT64_MAX && parser->content_length > WEB_IMAGE_INPUT_LIMIT) {
        response->error = "Image exceeds 32 KiB limit";
    }
    if (response->status >= 200 && (response->status >= 300 || response->error)) {
        response->done = true;
    }
    return 0;
}

static int read_body(http_parser *parser, const char *bytes, size_t length)
{
    response_t *response = parser->data;
    if (response->done) {
        return 0;
    }
    if (response->json) {
        if (length >= response->capacity - response->body_bytes || memchr(bytes, 0, length)) {
            response->error = "Invalid or oversized JSON";
            response->done = true;
        } else {
            memcpy(response->json + response->body_bytes, bytes, length);
            response->body_bytes += length;
            response->json[response->body_bytes] = 0;
        }
        return 0;
    }
    if (response->format) {
        size_t needed = response->body_bytes + length;
        if (needed > WEB_IMAGE_INPUT_LIMIT) {
            response->error = "Image exceeds 32 KiB limit";
            response->done = true;
            return 0;
        }
        if (needed > response->capacity) {
            size_t capacity = response->capacity ? response->capacity : CHUNK;
            while (capacity < needed) {
                capacity *= 2;
            }
            uint8_t *encoded = realloc(response->encoded, capacity);
            if (!encoded) {
                response->error = "Out of memory for image download";
                response->done = true;
                return 0;
            }
            response->encoded = encoded;
            response->capacity = capacity;
        }
        memcpy(response->encoded + response->body_bytes, bytes, length);
        response->body_bytes = needed;
        return 0;
    }
    size_t amount = receive_limit(response) - response->body_bytes;
    amount = length < amount ? length : amount;
    html_reader_read(&response->html, bytes, amount, response->plain);
    response->body_bytes += amount;
    if (response->html.search) {
        response->done = amount < length || response->html.search->blocked ||
                         response->html.search->count == WEB_SEARCH_LIMIT;
    } else if (amount < length) {
        response->html.document->clipped = true;
        response->done = true;
    } else if (response->html.document->clipped ||
               (response->html.primary[0] && !response->html.primary_depth && response->html.body_size)) {
        response->done = true;
    }
    return 0;
}

static int complete(http_parser *parser)
{
    response_t *response = parser->data;
    if (response->status >= 200) {
        response->done = true;
        http_parser_pause(parser, 1);
    } else {
        response->in_value = false;
        response->field_size = 0;
        response->error = NULL;
        response->plain = false;
        response->format = WEB_IMAGE_NONE;
    }
    return 0;
}

static bool within(int64_t deadline, const atomic_bool *cancelled)
{
    return !atomic_load(cancelled) && esp_timer_get_time() < deadline;
}

static bool again(ssize_t result, bool secure)
{
    if (secure) {
        return result == ESP_TLS_ERR_SSL_WANT_READ || result == ESP_TLS_ERR_SSL_WANT_WRITE;
    }
    return result < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINPROGRESS || errno == ENOTCONN);
}

static const char *request(response_t *response, const char *address, int64_t deadline, const atomic_bool *cancelled)
{
    struct http_parser_url parts;
    if (!parse_limited(address, &parts, response->json ? WEB_API_URL_LIMIT : WEB_URL_LIMIT)) {
        return "Invalid HTTP or HTTPS address";
    }
    bool secure = parts.field_data[UF_SCHEMA].len == 5;
    struct tm time;
    if (secure && !system_clock_local(&time)) {
        return "Waiting for time sync for HTTPS";
    }
    const char *host = address + parts.field_data[UF_HOST].off;
    int host_size = parts.field_data[UF_HOST].len;
    bool ipv6 = host[-1] == '[';
    const char *authority = ipv6 ? host - 1 : host;
    unsigned port = parts.port ? parts.port : secure ? 443 : 80;
    const char *origin = authority + strcspn(authority, "/?");
    char message[WEB_API_URL_LIMIT + 170];
    int length = snprintf(message, sizeof(message), "GET %s%s HTTP/1.1\r\nHost: %.*s\r\nUser-Agent: TinyPC/1\r\n"
                          "Accept: %s\r\n"
                          "Accept-Encoding: identity\r\nConnection: close\r\n\r\n",
                          *origin == '/' ? "" : "/", origin, (int)(origin - authority), authority,
                          response->json ? "application/json" : "text/html, text/plain, image/jpeg, image/png");
    if (length < 0 || (size_t)length >= sizeof(message)) {
        return "Address too long";
    }
    esp_tls_cfg_t cfg = {
        .crt_bundle_attach = secure ? esp_crt_bundle_attach : NULL,
        .addr_family = ipv6 ? ESP_TLS_AF_INET6 : ESP_TLS_AF_INET,
        .is_plain_tcp = !secure,
        .non_block = true,
        .timeout_ms = CONNECT_MS,
    };
    esp_tls_t *connection = esp_tls_init();
    if (!connection) {
        return "Out of memory";
    }
    int64_t connect_limit = esp_timer_get_time() + CONNECT_MS * 1000LL;
    connect_limit = connect_limit < deadline ? connect_limit : deadline;
    int state = 0;
    while (state == 0 && within(connect_limit, cancelled)) {
        state = esp_tls_conn_new_async(host, host_size, port, &cfg, connection);
        if (state == 0) {
            vTaskDelay(pdMS_TO_TICKS(10));
        }
    }
    const char *error = secure ? "TLS connection failed" : "HTTP connection failed";
    if (secure && state < 0) {
        esp_tls_error_handle_t handle;
        int flags = 0;
        int code = 0;
        if (esp_tls_get_error_handle(connection, &handle) == ESP_OK) {
            esp_tls_get_and_clear_last_error(handle, &code, &flags);
        }
        if (flags || code == -MBEDTLS_ERR_X509_CERT_VERIFY_FAILED) {
            if (flags & MBEDTLS_X509_BADCERT_EXPIRED) {
                error = "HTTPS certificate has expired";
            } else if (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) {
                error = "HTTPS certificate hostname mismatch";
            } else {
                error = "HTTPS certificate validation failed";
            }
            ESP_LOGW("web", "TLS_CERT_REJECT code=0x%x flags=0x%x", (unsigned)code, (unsigned)flags);
        }
    }
    size_t sent = 0;
    while (state == 1 && sent < (size_t)length && within(deadline, cancelled)) {
        ssize_t result = esp_tls_conn_write(connection, message + sent, length - sent);
        if (result > 0) {
            sent += result;
        } else if (again(result, secure)) {
            vTaskDelay(pdMS_TO_TICKS(10));
        } else {
            break;
        }
    }
    if (sent == (size_t)length) {
        static const http_parser_settings settings = {
            .on_header_field = header_field, .on_header_value = header_value, .on_headers_complete = headers_done,
            .on_body = read_body, .on_message_complete = complete,
        };
        http_parser parser;
        http_parser_init(&parser, HTTP_RESPONSE);
        parser.data = response;
        char input[CHUNK];
        size_t received = 0;
        error = "Incomplete HTTP response";
        while (!response->done && within(deadline, cancelled)) {
            ssize_t result = esp_tls_conn_read(connection, input, sizeof(input));
            if (result >= 0) {
                received += result;
                http_parser_execute(&parser, &settings, input, result);
                if (HTTP_PARSER_ERRNO(&parser) != HPE_OK && HTTP_PARSER_ERRNO(&parser) != HPE_PAUSED) {
                    error = "Invalid HTTP response";
                    break;
                }
                if (!result) {
                    break;
                }
                if (!response->done && received >= receive_limit(response) + 8192) {
                    error = "Response size limit";
                    break;
                }
            } else if (again(result, secure)) {
                vTaskDelay(pdMS_TO_TICKS(10));
            } else {
                break;
            }
        }
        if (response->done) {
            error = redirect(response->status) ? NULL : response->error;
        }
    }
    esp_tls_conn_destroy(connection);
    if (within(deadline, cancelled)) {
        return error;
    }
    if (!atomic_load(cancelled) && !response->format && !response->error && response->html.document &&
        response->status >= 200 && response->status < 300 && response->html.body_size) {
        response->html.document->clipped |= !response->done;
        return NULL;
    }
    return "Request timed out or cancelled";
}

bool web_fetch_json(const char *address, char *out, size_t capacity, const atomic_bool *cancelled)
{
    if (!capacity || strncmp(address, "https://", 8)) return false;
    response_t *res = calloc(1, sizeof *res);
    if (!res) return false;
    res->json = out;
    res->capacity = capacity;
    const char *error = request(res, address, esp_timer_get_time() + REQUEST_MS*1000LL, cancelled);
    bool ok = !error && res->status == 200 && res->json_type && res->done && res->body_bytes;
    if (!ok && !atomic_load(cancelled))
        ESP_LOGW("weather", "HTTP %u %s", res->status, error ? error : "unexpected response");
    free(res);
    return ok;
}

static bool fetch(response_t *response, web_document_t *document, web_search_results_t *search, const char *address,
                  const atomic_bool *cancelled, char error[64])
{
    if (wifi_service_status() != WIFI_STATUS_CONNECTED) {
        strcpy(error, "Connect to Wi-Fi first");
        return false;
    }
    int64_t deadline = esp_timer_get_time() + REQUEST_MS * 1000LL;
    char search_address[WEB_URL_LIMIT + 1];
    if (document) {
        web_document_reset(document);
    } else {
        memset(search, 0, sizeof(*search));
    }
    char *current = document ? document->address : search_address;
    strcpy(current, address);
    for (unsigned attempt = 0; attempt <= REDIRECT_LIMIT; ++attempt) {
        memset(response, 0, sizeof(*response));
        if (document) {
            html_reader_init(&response->html, document);
            response->html.wikipedia = wiki_host(current);
        } else {
            html_search_init(&response->html, search);
            if (wiki_host(current)) {
                html_search_wikipedia(&response->html);
            }
        }
        const char *failure = request(response, current, deadline, cancelled);
        if (document && !failure && response->format && response->status >= 200 && response->status < 300) {
            failure = web_image_decode(&document->image, response->format, response->encoded, response->body_bytes, cancelled);
        }
        free(response->encoded);
        if (failure) {
            html_reader_abort(&response->html);
            if (document) {
                web_document_reset(document);
            }
            snprintf(error, 64, "%s", failure);
            return false;
        }
        if (!redirect(response->status)) {
            if (response->status < 200 || response->status >= 300) {
                snprintf(error, 64, "HTTP status %u", response->status);
                return false;
            }
            if (search && (search->blocked || search->count == 0)) {
                strcpy(error, search->blocked ? "DuckDuckGo challenge" : "No search results");
                return false;
            }
            if (search && response->html.wikipedia) {
                unsigned valid = 0;
                for (unsigned i = 0; i < search->count; ++i) {
                    char resolved[WEB_URL_LIMIT + 1];
                    if (web_resolve(current, search->items[i].url, resolved)) {
                        search->items[valid] = search->items[i];
                        strcpy(search->items[valid++].url, resolved);
                    }
                }
                search->count = valid;
                if (!valid) {
                    strcpy(error, "No search results");
                    return false;
                }
            }
            html_reader_finish(&response->html);
            if (document && !document->text_size && !document->image.pixels) {
                strcpy(error, "No readable text");
                return false;
            }
            return true;
        }
        char next[WEB_URL_LIMIT + 1];
        if (!web_resolve(current, response->location, next)) {
            strcpy(error, "Unsupported redirect address");
            return false;
        }
        if (strncasecmp(current, "https://", 8) == 0 && strncasecmp(next, "https://", 8) != 0) {
            strcpy(error, "HTTPS downgrade redirect blocked");
            return false;
        }
        strcpy(current, next);
    }
    strcpy(error, "Redirect limit reached");
    return false;
}

static bool fetch_with_response(web_document_t *document, web_search_results_t *search, const char *address,
                                const atomic_bool *cancelled, char error[64])
{
    response_t *response = malloc(sizeof(*response));
    if (!response) {
        strcpy(error, "Out of memory");
        return false;
    }
    bool ok = fetch(response, document, search, address, cancelled, error);
    free(response);
    return ok;
}

bool web_fetch(web_document_t *document, const char *address, const atomic_bool *cancelled, char error[64])
{
    return fetch_with_response(document, NULL, address, cancelled, error);
}

bool web_search_fetch(web_search_results_t *results, const char *address, const atomic_bool *cancelled, char error[64])
{
    return fetch_with_response(NULL, results, address, cancelled, error);
}
