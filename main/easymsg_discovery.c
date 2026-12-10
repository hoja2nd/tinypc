#include "easymsg_discovery.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "button_events.h"
#include "cJSON.h"
#include "easymsg_identity.h"
#include "easymsg_service.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mbedtls/base64.h"
#include "utf8.h"
#include "wifi_service.h"

enum { DISCOVERY_PORT = 45889, TCP_PORT = 45890, UDP_MAX = 1024, PEERS_MAX = 6, PEER_LIFETIME_S = 20, BEACON_PERIOD_S = 2 };

typedef struct {
    easymsg_peer_t peer;
    int64_t seen_us;
} record_t;

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static bool wanted;
static bool running;
static bool listening;
static unsigned peer_count;
static record_t records[PEERS_MAX];

static bool bounded_json(const char *data, size_t size)
{
    bool quoted = false;
    bool escape = false;
    int depth = 0;
    for (size_t index = 0; index < size; ++index) {
        char c = data[index];
        if (!c) {
            return false;
        }
        if (quoted) {
            if (escape) {
                escape = false;
                if (c == 'u' && size - index >= 5 && memcmp(data + index + 1, "0000", 4) == 0) {
                    return false;
                }
            } else if (c == '\\') {
                escape = true;
            } else if (c == '"') {
                quoted = false;
            }
        } else if (c == '"') {
            quoted = true;
        } else if (c == '{' || c == '[') {
            if (++depth > 5) {
                return false;
            }
        } else if (c == '}' || c == ']') {
            if (--depth < 0) {
                return false;
            }
        }
    }
    return depth == 0 && !quoted;
}

static const char *str_field(const cJSON *object, const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, name));
}

static bool number_field(const cJSON *object, const char *name, double value)
{
    return cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(object, name)) == value;
}

static bool copy_name(char dest[EASYMSG_PEER_NAME_BYTES], const char *source)
{
    size_t bytes = 0;
    unsigned units = 0;
    bool truncated = false;
    while (*source) {
        const char *begin = source;
        uint32_t code = utf8_next(&source);
        units += code > 0xffff ? 2 : 1;
        if (units > 80) {
            return false;
        }
        size_t width = source - begin;
        truncated |= bytes + width >= EASYMSG_PEER_NAME_BYTES;
        if (truncated) {
            continue;
        }
        if (code < 32 || code == 127) {
            dest[bytes++] = '?';
        } else {
            memcpy(dest + bytes, begin, width);
            bytes += width;
        }
    }
    dest[bytes] = '\0';
    return true;
}

static bool parse_peer(const cJSON *object, easymsg_peer_t *peer)
{
    if (!cJSON_IsObject(object)) {
        return false;
    }
    const char *app = str_field(object, "app");
    const char *type = str_field(object, "type");
    if (!app || strcmp(app, "easymsg") || !type || strcmp(type, "beacon") ||
        !number_field(object, "v", 1) || !number_field(object, "port", TCP_PORT)) {
        return false;
    }
    const char *id = str_field(object, "deviceId");
    const char *name = str_field(object, "name");
    const char *key = str_field(object, "publicKey");
    if (!id || !*id || strlen(id) >= sizeof(peer->id) || !name || !key || strlen(key) != 44) {
        return false;
    }
    for (const unsigned char *c = (const unsigned char *)id; *c; ++c) {
        if (!(isalnum(*c) || *c == '-' || *c == '_')) {
            return false;
        }
    }
    size_t size = 0;
    if (mbedtls_base64_decode(peer->public_key, sizeof(peer->public_key), &size,
                              (const uint8_t *)key, 44) != 0 || size != sizeof(peer->public_key) ||
        !copy_name(peer->name, name)) {
        return false;
    }
    strcpy(peer->id, id);
    return true;
}

static bool decode(const char *data, size_t size, easymsg_peer_t *peer, bool *reply)
{
    if (!size || size > UDP_MAX || !bounded_json(data, size)) {
        return false;
    }
    cJSON *object = cJSON_ParseWithLengthOpts(data, size + 1, NULL, true);
    bool valid = parse_peer(object, peer);
    if (reply) {
        *reply = valid && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(object, "replyRequested"));
    }
    cJSON_Delete(object);
    return valid;
}

static bool requested(void)
{
    portENTER_CRITICAL(&lock);
    bool active = wanted;
    portEXIT_CRITICAL(&lock);
    return active;
}

static void update_peer(const easymsg_peer_t *peer)
{
    bool found_new = false;
    bool changed = false;
    int64_t now = esp_timer_get_time();
    portENTER_CRITICAL(&lock);
    if (wanted) {
        unsigned index = 0;
        while (index < peer_count && strcmp(records[index].peer.id, peer->id)) {
            ++index;
        }
        if (index == peer_count && peer_count < PEERS_MAX) {
            ++peer_count;
            found_new = changed = true;
        } else if (index < peer_count && !memcmp(records[index].peer.public_key, peer->public_key, sizeof(peer->public_key))) {
            changed = records[index].peer.address != peer->address || strcmp(records[index].peer.name, peer->name);
            records[index].seen_us = now;
        }
        if (changed) {
            records[index] = (record_t){.peer = *peer, .seen_us = now};
        }
    }
    portEXIT_CRITICAL(&lock);
    if (found_new) {
        ESP_LOGI("easymsg", "DISCOVERY_PEER_FOUND");
    }
    if (changed) {
        button_events_notify_app();
    }
}

static void expire(void)
{
    int64_t limit = esp_timer_get_time() - PEER_LIFETIME_S * 1000000LL;
    portENTER_CRITICAL(&lock);
    unsigned kept = 0;
    for (unsigned i = 0; i < peer_count; ++i) {
        if (records[i].seen_us >= limit) {
            records[kept++] = records[i];
        }
    }
    bool changed = kept != peer_count;
    peer_count = kept;
    portEXIT_CRITICAL(&lock);
    if (changed) {
        button_events_notify_app();
    }
}

static void set_listening(bool up)
{
    portENTER_CRITICAL(&lock);
    up = up && wanted;
    bool changed = listening != up;
    listening = up;
    if (!up) {
        peer_count = 0;
    }
    portEXIT_CRITICAL(&lock);
    if (changed) {
        button_events_notify_app();
    }
}

static int open_discovery(void)
{
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(DISCOVERY_PORT)};
    const struct timeval timeout = {.tv_usec = 200000};
    const int broadcast = 1;
    if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) != 0 ||
        setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &broadcast, sizeof(broadcast)) != 0 ||
        bind(fd, (struct sockaddr *)&address, sizeof(address)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static bool same_lan(uint32_t source, uint32_t local, uint32_t netmask)
{
    if (source == local || (source & netmask) != (local & netmask)) {
        return false;
    }
    uint32_t host = source & ~netmask;
    return lwip_ntohl(~netmask) == 1 || (host && host != ~netmask);
}

static void send_beacon(int fd, uint32_t target, const char *id, const char *public_key, bool reply)
{
    char packet[240];
    int length = snprintf(packet, sizeof(packet), "{\"type\":\"beacon\",\"app\":\"easymsg\",\"v\":1,"
                          "\"deviceId\":\"%s\",\"name\":\"TinyPC\",\"publicKey\":\"%s\",\"port\":45890%s}",
                          id, public_key, reply ? ",\"replyRequested\":true" : "");
    if (length <= 0 || length >= sizeof(packet)) {
        return;
    }
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(DISCOVERY_PORT), .sin_addr.s_addr = target};
    sendto(fd, packet, length, 0, (struct sockaddr *)&address, sizeof(address));
}

static void discovery_task(void *context)
{
    int fd = -1;
    wifi_ipv4_t previous = {0};
    char id[EASYMSG_ID_BYTES] = {0};
    char public_key[EASYMSG_PUBLIC_BASE64_BYTES];
    int64_t next_announcement = 0;
    for (;;) {
        wifi_ipv4_t network;
        bool active = requested();
        bool online = active && wifi_service_local_ipv4(&network);
        if (fd >= 0 && (!online || previous.address != network.address || previous.netmask != network.netmask ||
                        previous.gateway != network.gateway)) {
            close(fd);
            fd = -1;
            set_listening(false);
        }
        if (!active) {
            portENTER_CRITICAL(&lock);
            bool finished = !wanted;
            if (finished) {
                running = false;
            }
            portEXIT_CRITICAL(&lock);
            if (finished) {
                vTaskDelete(NULL);
                return;
            }
        }
        if (!online) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        if (fd < 0) {
            fd = open_discovery();
            if (fd < 0) {
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
            if (!id[0] && easymsg_public_identity(id, public_key) != ESP_OK) {
                ESP_LOGW("easymsg", "Discovery identity unavailable");
            }
            previous = network;
            next_announcement = 0;
            set_listening(true);
        }
        int64_t now = esp_timer_get_time();
        if (id[0] && now >= next_announcement) {
            send_beacon(fd, network.address | ~network.netmask, id, public_key, false);
            // A hotspot may filter Wi-Fi broadcasts. Probe only its LAN gateway.
            if (same_lan(network.gateway, network.address, network.netmask)) {
                send_beacon(fd, network.gateway, id, public_key, true);
            }
            easymsg_peer_t paired;
            for (unsigned index = 0; easymsg_service_trusted(index, &paired); ++index) {
                if (paired.address != network.gateway && same_lan(paired.address, network.address, network.netmask)) {
                    send_beacon(fd, paired.address, id, public_key, true);
                }
            }
            next_announcement = now + BEACON_PERIOD_S * 1000000LL;
        }
        char packet[UDP_MAX + 1];
        struct sockaddr_in source;
        socklen_t address_size = sizeof(source);
        int length = recvfrom(fd, packet, sizeof(packet), 0, (struct sockaddr *)&source, &address_size);
        if (length > 0 && length <= UDP_MAX && address_size == sizeof(source) &&
            same_lan(source.sin_addr.s_addr, network.address, network.netmask)) {
            packet[length] = '\0';
            easymsg_peer_t peer = {.address = source.sin_addr.s_addr};
            bool reply = false;
            if (decode(packet, length, &peer, &reply) && strcmp(peer.id, id) != 0) {
                update_peer(&peer);
                if (reply && id[0]) {
                    send_beacon(fd, peer.address, id, public_key, false);
                }
            } else if (strstr(packet, "\"pair_request\"")) {
                easymsg_service_pair_packet(packet, length, source.sin_addr.s_addr);
            }
        } else if (length < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
            close(fd);
            fd = -1;
            set_listening(false);
            vTaskDelay(pdMS_TO_TICKS(200));
        }
        expire();
        if (length > 0) {
            vTaskDelay(pdMS_TO_TICKS(1));
        }
    }
}

esp_err_t easymsg_discovery_start(void)
{
    portENTER_CRITICAL(&lock);
    wanted = true;
    bool exists = running;
    running = true;
    portEXIT_CRITICAL(&lock);
    if (!exists && xTaskCreate(discovery_task, "easymsg-discovery", 6144, NULL, tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        portENTER_CRITICAL(&lock);
        running = false;
        wanted = false;
        portEXIT_CRITICAL(&lock);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void easymsg_discovery_stop(void)
{
    portENTER_CRITICAL(&lock);
    wanted = false;
    listening = false;
    peer_count = 0;
    portEXIT_CRITICAL(&lock);
}

unsigned easymsg_discovery_count(bool *open)
{
    portENTER_CRITICAL(&lock);
    *open = listening;
    unsigned count = peer_count;
    portEXIT_CRITICAL(&lock);
    return count;
}

bool easymsg_discovery_peer(unsigned index, easymsg_peer_t *peer)
{
    portENTER_CRITICAL(&lock);
    bool exists = index < peer_count;
    if (exists) {
        *peer = records[index].peer;
    }
    portEXIT_CRITICAL(&lock);
    return exists;
}

#ifdef CONFIG_TINYPC_NETWORK_TESTS
#include <assert.h>

void easymsg_test_packets(void)
{
    static const char fixture[] = "{\"type\":\"beacon\",\"app\":\"easymsg\",\"v\":1,\"deviceId\":\"fixture_1\","
        "\"name\":\"시험 PC\",\"port\":45890,\"publicKey\":\"AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8=\"}";
    easymsg_peer_t peer = {0};
    assert(decode(fixture, sizeof(fixture) - 1, &peer, NULL));
    assert(strcmp(peer.id, "fixture_1") == 0 && strcmp(peer.name, "시험 PC") == 0 && peer.public_key[31] == 31);
    char invalid[sizeof(fixture)];
    memcpy(invalid, fixture, sizeof(invalid));
    strstr(invalid, "45890")[4] = '1';
    assert(!decode(invalid, sizeof(invalid) - 1, &peer, NULL));
    assert(!bounded_json("[[[[[[{}]]]]]]", sizeof("[[[[[[{}]]]]]]") - 1));
    assert(same_lan(lwip_htonl(0xc0a80102), lwip_htonl(0xc0a80103), lwip_htonl(0xffffff00)));
    assert(!same_lan(lwip_htonl(0xc0a80002), lwip_htonl(0xc0a80103), lwip_htonl(0xffffff00)));
    ESP_LOGI("easymsg", "BEACON_FORMAT_AND_SUBNET_PASS");
}
#endif
