#include "easymsg_service.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "button_events.h"
#include "easymsg_crypto.h"
#include "easymsg_identity.h"
#include "easymsg_wire.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"
#include "storage.h"
#include "utf8.h"
#include "wifi_service.h"

enum { PAIR_PACKET_LIMIT = 1024, DISCOVERY_PORT = 45889, TCP_PORT = 45890,
       PAIR_TIMEOUT_US = 90000000, HEARTBEAT_US = 12000000, PEER_TIMEOUT_US = 38000000 };

typedef struct {
    uint32_t version;
    unsigned count;
    easymsg_peer_t peers[EASYMSG_TRUST_LIMIT];
} trust_t;

typedef struct {
    uint32_t version;
    uint32_t next;
    uint8_t hashes[EASYMSG_HISTORY_LIMIT][32];
} receipts_t;

typedef struct {
    easymsg_action_t type;
    easymsg_peer_t peer;
    char text[EASYMSG_TEXT_LIMIT + 1];
} command_t;

typedef struct {
    char data[PAIR_PACKET_LIMIT + 1];
    uint32_t address;
} pair_packet_t;

typedef struct {
    easymsg_wire_t *wire;
    bool outbound;
    int64_t last_read;
    int64_t next_ping;
    char awaiting[65];
    int64_t ack_deadline;
} connection_t;

typedef struct {
    atomic_bool stop;
    easymsg_snapshot_t view;
    trust_t trust;
    receipts_t receipts;
    easymsg_message_t messages[EASYMSG_HISTORY_LIMIT];
    uint32_t order;
    bool storage_ok;
    bool command_pending;
    command_t command;
    pair_packet_t incoming;
    char local_id[EASYMSG_ID_BYTES];
    char local_public[EASYMSG_PUBLIC_BASE64_BYTES];
    char outgoing_pair[PAIR_PACKET_LIMIT + 1];
    uint32_t pair_address;
    unsigned pair_repeats;
    int64_t repeat_at;
    int64_t pair_deadline;
    int listener;
    wifi_ipv4_t network;
    connection_t links[EASYMSG_CONNECTION_LIMIT];
    int64_t next_probe;
    unsigned probe_index;
} service_t;

static const char *TAG = "easymsg";
static const char *TRUST_FILE = "easymsg-peers.v1";
static const char *RECEIPTS_FILE = "easymsg-receipts.v1";
static portMUX_TYPE guard = portMUX_INITIALIZER_UNLOCKED;
static service_t *active;
static StaticSemaphore_t stopped_buffer;
static SemaphoreHandle_t stopped;

static bool is_string(const char *text, size_t capacity)
{
    if (!memchr(text, '\0', capacity)) {
        return false;
    }
    while (*text) {
        const char *before = text;
        if (utf8_next(&text) == 0xfffd && text - before == 1) {
            return false;
        }
    }
    return true;
}

static bool valid_peer(const easymsg_peer_t *peer)
{
    return is_string(peer->id, sizeof(peer->id)) && easymsg_valid_id(peer->id) &&
           is_string(peer->name, sizeof(peer->name));
}

static void publish(service_t *service, const char *notice)
{
    portENTER_CRITICAL(&guard);
    service->view.notice = notice;
    service->view.trusted = service->trust.count;
    for (unsigned i = 0; i < EASYMSG_CONNECTION_LIMIT; ++i) {
        const easymsg_peer_t *peer = easymsg_wire_peer(service->links[i].wire);
        strcpy(service->view.connected[i], peer ? peer->id : "");
    }
    portEXIT_CRITICAL(&guard);
    button_events_notify_app();
}

static int trust_index(const service_t *service, const char *id)
{
    for (unsigned i = 0; i < service->trust.count; ++i) {
        if (!strcmp(service->trust.peers[i].id, id)) {
            return i;
        }
    }
    return -1;
}

static bool trusted_lookup(const char *id, easymsg_peer_t *peer)
{
    int index = trust_index(active, id);
    if (index < 0) {
        return false;
    }
    *peer = active->trust.peers[index];
    return true;
}

static bool same_lan(const wifi_ipv4_t *network, uint32_t source)
{
    uint32_t host = source & ~network->netmask;
    return source != network->address && (source & network->netmask) == (network->address & network->netmask) &&
           (ntohl(~network->netmask) == 1 || (host && host != ~network->netmask));
}

static void store_message(service_t *service, unsigned slot, const easymsg_message_t *message)
{
    portENTER_CRITICAL(&guard);
    service->messages[slot] = *message;
    portEXIT_CRITICAL(&guard);
}

static bool append_message(service_t *service, easymsg_message_t *message)
{
    if (service->order == UINT32_MAX) {
        return false;
    }
    message->order = service->order + 1;
    store_message(service, service->order % EASYMSG_HISTORY_LIMIT, message);
    service->order = message->order;
    return true;
}

static void read_storage(service_t *service)
{
    trust_t trust = {.version = 1};
    size_t length;
    esp_err_t result = storage_read(TRUST_FILE, &trust, sizeof(trust), &length);
    bool ok = result == ESP_ERR_NOT_FOUND ||
              (result == ESP_OK && length == sizeof(trust) && trust.version == 1 && trust.count <= EASYMSG_TRUST_LIMIT);
    for (unsigned i = 0; ok && i < trust.count; ++i) {
        ok = valid_peer(&trust.peers[i]);
    }
    if (ok) {
        portENTER_CRITICAL(&guard);
        service->trust = trust;
        portEXIT_CRITICAL(&guard);
    }
    service->receipts.version = 1;
    result = storage_read(RECEIPTS_FILE, &service->receipts, sizeof(service->receipts), &length);
    ok = ok && (result == ESP_ERR_NOT_FOUND || (result == ESP_OK && length == sizeof(service->receipts) &&
                service->receipts.version == 1 && service->receipts.next < EASYMSG_HISTORY_LIMIT));
    service->storage_ok = ok;
}

static void forget_offer(service_t *service)
{
    portENTER_CRITICAL(&guard);
    memset(service->view.code, 0, sizeof(service->view.code));
    memset(&service->view.pairing, 0, sizeof(service->view.pairing));
    portEXIT_CRITICAL(&guard);
    service->pair_deadline = 0;
    service->pair_repeats = 0;
    mbedtls_platform_zeroize(service->outgoing_pair, sizeof(service->outgoing_pair));
}

static void offer(service_t *service, const easymsg_peer_t *peer, const char code[7])
{
    portENTER_CRITICAL(&guard);
    service->view.pairing = *peer;
    memcpy(service->view.code, code, sizeof(service->view.code));
    portEXIT_CRITICAL(&guard);
    service->pair_deadline = esp_timer_get_time() + PAIR_TIMEOUT_US;
    publish(service, NULL);
    ESP_LOGI(TAG, "PAIR_COMPARISON_READY");
}

static void send_pair_packet(service_t *service)
{
    struct sockaddr_in target = {.sin_family = AF_INET, .sin_port = htons(DISCOVERY_PORT),
                                 .sin_addr.s_addr = service->pair_address};
    int fd = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (fd >= 0) {
        sendto(fd, service->outgoing_pair, strlen(service->outgoing_pair), MSG_DONTWAIT,
               (struct sockaddr *)&target, sizeof(target));
        close(fd);
    }
    --service->pair_repeats;
    service->repeat_at = esp_timer_get_time() + 350000;
}

static bool begin_pair(service_t *service, const easymsg_peer_t *peer)
{
    if (!valid_peer(peer) || !strcmp(peer->id, service->local_id) || trust_index(service, peer->id) >= 0 ||
        !service->local_id[0] || !same_lan(&service->network, peer->address) || service->view.code[0] ||
        service->trust.count == EASYMSG_TRUST_LIMIT || !service->storage_ok) {
        return false;
    }
    char clear[384], code[7], encoded[560];
    uint8_t shared[32], box[sizeof(clear) + EASYMSG_BOX_OVERHEAD];
    size_t length;
    int written = snprintf(clear, sizeof(clear),
        "{\"targetDeviceId\":\"%s\",\"mode\":\"nearby\",\"requester\":{\"deviceId\":\"%s\","
        "\"name\":\"TinyPC\",\"publicKey\":\"%s\"}}", peer->id, service->local_id, service->local_public);
    bool ok = written > 0 && written < sizeof(clear) &&
              easymsg_identity_shared(peer->public_key, shared) == ESP_OK &&
              easymsg_pair_code(shared, service->local_id, peer->id, code) &&
              easymsg_seal(shared, clear, box, sizeof(box), &length) &&
              easymsg_to_base64(encoded, sizeof(encoded), box, length);
    mbedtls_platform_zeroize(shared, sizeof(shared));
    if (ok) {
        written = snprintf(service->outgoing_pair, sizeof(service->outgoing_pair),
            "{\"type\":\"pair_request\",\"app\":\"easymsg\",\"v\":1,\"senderPublicKey\":\"%s\",\"box\":\"%s\"}",
            service->local_public, encoded);
        ok = written > 0 && written < sizeof(service->outgoing_pair);
    }
    if (ok) {
        offer(service, peer, code);
        service->pair_address = peer->address;
        service->pair_repeats = 3;
        send_pair_packet(service);
    }
    mbedtls_platform_zeroize(code, sizeof(code));
    return ok;
}

static void receive_pair(service_t *service, const pair_packet_t *packet)
{
    if (!service->local_id[0] || !service->storage_ok || service->trust.count == EASYMSG_TRUST_LIMIT ||
        service->view.code[0] || !same_lan(&service->network, packet->address)) {
        return;
    }
    cJSON *outer = easymsg_json_parse(packet->data);
    const char *app = easymsg_json_string(outer, "app"), *type = easymsg_json_string(outer, "type");
    const cJSON *version = cJSON_GetObjectItemCaseSensitive(outer, "v");
    const char *sender = easymsg_json_string(outer, "senderPublicKey");
    uint8_t box[PAIR_PACKET_LIMIT * 3 / 4], shared[32];
    easymsg_peer_t peer = {.address = packet->address};
    char clear[sizeof(box)], code[7];
    size_t length;
    cJSON *payload = NULL;
    if (app && !strcmp(app, "easymsg") && type && !strcmp(type, "pair_request") &&
        cJSON_IsNumber(version) && version->valuedouble == 1 &&
        easymsg_key_from_base64(sender, peer.public_key) &&
        easymsg_from_base64(box, sizeof(box), &length, easymsg_json_string(outer, "box")) &&
        easymsg_identity_shared(peer.public_key, shared) == ESP_OK &&
        easymsg_unseal(shared, box, length, clear, sizeof(clear))) {
        payload = easymsg_json_parse(clear);
    }
    const char *target = easymsg_json_string(payload, "targetDeviceId");
    const char *mode = easymsg_json_string(payload, "mode");
    const cJSON *requester = cJSON_GetObjectItemCaseSensitive(payload, "requester");
    const char *id = easymsg_json_string(requester, "deviceId"), *name = easymsg_json_string(requester, "name");
    const char *public_key = easymsg_json_string(requester, "publicKey");
    if (target && !strcmp(target, service->local_id) && mode && !strcmp(mode, "nearby") &&
        easymsg_valid_id(id) && strcmp(id, service->local_id) && trust_index(service, id) < 0 && name &&
        strlen(name) < sizeof(peer.name) && is_string(name, strlen(name) + 1) &&
        public_key && !strcmp(sender, public_key) && easymsg_pair_code(shared, service->local_id, id, code)) {
        strcpy(peer.id, id);
        strcpy(peer.name, name);
        offer(service, &peer, code);
    }
    cJSON_Delete(payload);
    cJSON_Delete(outer);
    mbedtls_platform_zeroize(shared, sizeof(shared));
    mbedtls_platform_zeroize(clear, sizeof(clear));
    mbedtls_platform_zeroize(code, sizeof(code));
}

static void approve(service_t *service)
{
    if (!service->pair_deadline || esp_timer_get_time() >= service->pair_deadline) {
        publish(service, "Pairing expired");
        return;
    }
    trust_t candidate = service->trust;
    candidate.peers[candidate.count++] = service->view.pairing;
    if (storage_replace(TRUST_FILE, &candidate, sizeof(candidate)) != ESP_OK) {
        publish(service, "Could not save device");
        return;
    }
    portENTER_CRITICAL(&guard);
    service->trust = candidate;
    portEXIT_CRITICAL(&guard);
    forget_offer(service);
    publish(service, "Device registered");
    ESP_LOGI(TAG, "PAIR_APPROVED_SAVED");
}

static connection_t *connection_for(service_t *service, const char *id)
{
    for (unsigned i = 0; i < EASYMSG_CONNECTION_LIMIT; ++i) {
        const easymsg_peer_t *peer = easymsg_wire_peer(service->links[i].wire);
        if (id ? peer && !strcmp(peer->id, id) : !peer) {
            return &service->links[i];
        }
    }
    return NULL;
}

static void close_wire(connection_t *link)
{
    easymsg_wire_close(link->wire);
    *link = (connection_t){0};
}

static void drop_wire(service_t *service, connection_t *link, const char *notice)
{
    close_wire(link);
    publish(service, notice);
}

static int listener(uint32_t address)
{
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        return -1;
    }
    const int enabled = 1;
    struct sockaddr_in local = {.sin_family = AF_INET, .sin_port = htons(TCP_PORT), .sin_addr.s_addr = address};
    if (setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &enabled, sizeof(enabled)) < 0 ||
        fcntl(fd, F_SETFL, O_NONBLOCK) < 0 || bind(fd, (struct sockaddr *)&local, sizeof(local)) < 0 || listen(fd, 2) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int dial(service_t *service, uint32_t address)
{
    if (!same_lan(&service->network, address)) {
        return -1;
    }
    int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (fd < 0) {
        return -1;
    }
    struct sockaddr_in target = {.sin_family = AF_INET, .sin_port = htons(TCP_PORT), .sin_addr.s_addr = address};
    if (fcntl(fd, F_SETFL, O_NONBLOCK) >= 0) {
        if (connect(fd, (struct sockaddr *)&target, sizeof(target)) == 0) {
            return fd;
        }
        if (errno == EINPROGRESS) {
            int64_t deadline = esp_timer_get_time() + 2200000;
            while (!atomic_load(&service->stop) && esp_timer_get_time() < deadline) {
                struct timeval period = {.tv_usec = 50000};
                fd_set fds;
                FD_ZERO(&fds);
                FD_SET(fd, &fds);
                int ready = select(fd + 1, NULL, &fds, NULL, &period);
                if (ready) {
                    int error;
                    socklen_t length = sizeof(error);
                    if (ready == 1 && getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) == 0 && !error) {
                        return fd;
                    }
                    break;
                }
            }
        }
    }
    close(fd);
    return -1;
}

static connection_t *authenticate(service_t *service, int fd, const char *expected_id, bool replace)
{
    easymsg_wire_t *wire = easymsg_wire_open(fd, &service->stop);
    if (!wire || !easymsg_wire_authenticate(wire, service->local_id, service->local_public, expected_id, trusted_lookup)) {
        easymsg_wire_close(wire);
        ESP_LOGI(TAG, "TCP_AUTH_REJECTED");
        return NULL;
    }
    const char *id = easymsg_wire_peer(wire)->id;
    connection_t *link = connection_for(service, id);
    int64_t now = esp_timer_get_time();
    bool outbound = expected_id != NULL;
    bool prefer_outbound = strcmp(service->local_id, id) < 0;
    if (link && now - link->last_read < PEER_TIMEOUT_US &&
        (link->outbound == prefer_outbound || outbound != prefer_outbound)) {
        easymsg_wire_close(wire);
        return link;
    }
    if (!link) {
        link = connection_for(service, NULL);
    }
    if (!link && replace) {
        link = &service->links[0];
        for (unsigned i = 1; i < EASYMSG_CONNECTION_LIMIT; ++i) {
            if (service->links[i].last_read < link->last_read) {
                link = &service->links[i];
            }
        }
    }
    if (!link) {
        easymsg_wire_close(wire);
        return NULL;
    }
    close_wire(link);
    *link = (connection_t){.wire = wire, .outbound = outbound, .last_read = now, .next_ping = now + HEARTBEAT_US};
    publish(service, "Connected");
    unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI(TAG, "TCP_V3_MUTUAL_AUTH_PASS heap=%u minimum=%u largest=%u",
             (unsigned)heap_caps_get_free_size(caps), (unsigned)heap_caps_get_minimum_free_size(caps),
             (unsigned)heap_caps_get_largest_free_block(caps));
    return link;
}

static void accept_connection(service_t *service)
{
    struct sockaddr_in source;
    socklen_t size = sizeof(source);
    int fd = accept(service->listener, (struct sockaddr *)&source, &size);
    if (fd < 0) {
        return;
    }
    if (!service->storage_ok || !service->local_id[0] || size != sizeof(source) ||
        !same_lan(&service->network, source.sin_addr.s_addr)) {
        close(fd);
        return;
    }
    authenticate(service, fd, NULL, false);
}

static bool known_route(const easymsg_peer_t *peer, easymsg_peer_t *nearby)
{
    for (unsigned index = 0; easymsg_discovery_peer(index, nearby); ++index) {
        if (!strcmp(peer->id, nearby->id) && !memcmp(peer->public_key, nearby->public_key, sizeof(peer->public_key))) {
            return true;
        }
    }
    return false;
}

static connection_t *connect_peer(service_t *service, const easymsg_peer_t *peer, bool interactive)
{
    connection_t *link = connection_for(service, peer->id);
    if (link) {
        return link;
    }
    easymsg_peer_t nearby;
    bool found = known_route(peer, &nearby);
    if (!service->storage_ok || !service->local_id[0] || trust_index(service, peer->id) < 0) {
        if (interactive) {
            publish(service, "Device unavailable");
        }
        return NULL;
    }
    if (interactive) {
        publish(service, "Connecting...");
    }
    int fd = dial(service, found ? nearby.address : peer->address);
    if (fd >= 0) {
        link = authenticate(service, fd, peer->id, interactive);
    }
    if (!link && interactive) {
        publish(service, fd < 0 ? "Device offline" : "Authentication failed");
    }
    return link;
}

static int locate_outgoing(const service_t *service, const char *peer, const char *id)
{
    for (unsigned i = 0; i < EASYMSG_HISTORY_LIMIT; ++i) {
        const easymsg_message_t *item = &service->messages[i];
        if (item->order && item->delivery != EASYMSG_RECEIVED &&
            !strcmp(item->peer, peer) && !strcmp(item->id, id)) {
            return i;
        }
    }
    return -1;
}

static bool send_type(connection_t *link, const char *type, const char *id, const char *text)
{
    cJSON *message = cJSON_CreateObject();
    bool ok = message && cJSON_AddStringToObject(message, "type", type) &&
              (!id || cJSON_AddStringToObject(message, "id", id)) &&
              (!text || cJSON_AddStringToObject(message, "text", text));
    if (ok && text) {
        char datetime[24];
        time_t now = time(NULL);
        struct tm utc;
        if (now > 1700000000 && gmtime_r(&now, &utc) &&
            strftime(datetime, sizeof(datetime), "%Y-%m-%dT%H:%M:%SZ", &utc)) {
            ok = cJSON_AddStringToObject(message, "at", datetime) != NULL;
        }
    }
    if (ok) {
        ok = easymsg_wire_send(link->wire, message);
    }
    cJSON_Delete(message);
    return ok;
}

static void make_id(char id[65])
{
    static const char hex[] = "0123456789abcdef";
    uint8_t bytes[12];
    esp_fill_random(bytes, sizeof(bytes));
    for (unsigned i = 0; i < sizeof(bytes); ++i) {
        id[i * 2] = hex[bytes[i] >> 4];
        id[i * 2 + 1] = hex[bytes[i] & 15];
    }
}

static void send_message(service_t *service, const easymsg_peer_t *peer, const char *text)
{
    easymsg_message_t item = {.delivery = EASYMSG_PENDING};
    if (text) {
        strcpy(item.peer, peer->id);
        strcpy(item.text, text);
        make_id(item.id);
        bool saved = *text && is_string(text, strlen(text) + 1) && append_message(service, &item);
        portENTER_CRITICAL(&guard);
        service->view.send_saved = saved ? 1 : -1;
        portEXIT_CRITICAL(&guard);
        if (!saved) {
            publish(service, "Could not queue message");
            return;
        }
        publish(service, "Message queued");
    } else {
        for (unsigned i = 0; i < EASYMSG_HISTORY_LIMIT; ++i) {
            const easymsg_message_t *entry = &service->messages[i];
            if (entry->delivery == EASYMSG_PENDING && entry->order > item.order && !strcmp(entry->peer, peer->id)) {
                item = *entry;
            }
        }
        if (!item.order) {
            publish(service, "No message to retry");
            return;
        }
    }
    connection_t *link = connect_peer(service, peer, true);
    if (!link) {
        return;
    }
    if (link->awaiting[0]) {
        publish(service, "Waiting for prior receipt");
        return;
    }
    if (!send_type(link, "text", item.id, item.text)) {
        drop_wire(service, link, "Send failed; retry message");
        return;
    }
    if (easymsg_wire_acks(link->wire)) {
        strcpy(link->awaiting, item.id);
        link->ack_deadline = esp_timer_get_time() + 6000000;
        publish(service, "Waiting for delivery");
    } else {
        item.delivery = EASYMSG_SENT_UNCONFIRMED;
        store_message(service, (item.order - 1) % EASYMSG_HISTORY_LIMIT, &item);
        publish(service, "Sent without receipt");
    }
}

static bool remember(service_t *service, const char *peer, const char *id, bool *duplicate)
{
    char input[131];
    int length = snprintf(input, sizeof(input), "%s|%s", peer, id);
    uint8_t digest[32];
    if (length <= 0 || length >= sizeof(input) ||
        mbedtls_md(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), (const unsigned char *)input, length, digest)) {
        return false;
    }
    for (unsigned i = 0; i < EASYMSG_HISTORY_LIMIT; ++i) {
        if (!memcmp(digest, service->receipts.hashes[i], sizeof(digest))) {
            *duplicate = true;
            return true;
        }
    }
    receipts_t candidate = service->receipts;
    memcpy(candidate.hashes[candidate.next], digest, sizeof(digest));
    candidate.next = (candidate.next + 1) % EASYMSG_HISTORY_LIMIT;
    if (storage_replace(RECEIPTS_FILE, &candidate, sizeof(candidate)) != ESP_OK) {
        return false;
    }
    service->receipts = candidate;
    *duplicate = false;
    return true;
}

static bool receive_message(service_t *service, connection_t *link, const cJSON *payload)
{
    const char *type = easymsg_json_string(payload, "type"), *id = easymsg_json_string(payload, "id");
    const char *peer = easymsg_wire_peer(link->wire)->id;
    if (!type) {
        return false;
    }
    if (!strcmp(type, "ping") || !strcmp(type, "pong")) {
        return easymsg_wire_heartbeat(link->wire) && (strcmp(type, "ping") || send_type(link, "pong", NULL, NULL));
    }
    if (!easymsg_valid_id(id)) {
        return false;
    }
    if (!strcmp(type, "received")) {
        if (!easymsg_wire_acks(link->wire)) {
            return false;
        }
        int slot = locate_outgoing(service, peer, id);
        if (slot >= 0 && service->messages[slot].delivery == EASYMSG_PENDING) {
            easymsg_message_t item = service->messages[slot];
            item.delivery = EASYMSG_DELIVERED;
            store_message(service, slot, &item);
            if (!strcmp(link->awaiting, id)) {
                link->awaiting[0] = '\0';
            }
            publish(service, "Delivered");
            ESP_LOGI(TAG, "TEXT_ACK_PASS");
        }
        return true;
    }
    if (strcmp(type, "text")) {
        return false;
    }
    const char *text = easymsg_json_string(payload, "text");
    if (!text || strlen(text) > EASYMSG_TEXT_LIMIT || !is_string(text, strlen(text) + 1)) {
        return false;
    }
    bool duplicate;
    if (service->order == UINT32_MAX || !remember(service, peer, id, &duplicate)) {
        return false;
    }
    if (!duplicate) {
        easymsg_message_t item = {.delivery = EASYMSG_RECEIVED};
        strcpy(item.peer, peer);
        strcpy(item.id, id);
        strcpy(item.text, text);
        if (!append_message(service, &item)) {
            return false;
        }
        publish(service, "Message received");
        ESP_LOGI(TAG, "TEXT_RECEIVED bytes=%u", (unsigned)strlen(text));
    } else {
        ESP_LOGI(TAG, "DUPLICATE_SUPPRESSED");
    }
    return !easymsg_wire_acks(link->wire) || send_type(link, "received", id, NULL);
}

static void remove_peer(service_t *service, const char *id)
{
    int index = trust_index(service, id);
    if (index < 0) {
        return;
    }
    trust_t updated = service->trust;
    --updated.count;
    memmove(updated.peers + index, updated.peers + index + 1,
            (updated.count - index) * sizeof(updated.peers[0]));
    memset(updated.peers + updated.count, 0, sizeof(updated.peers[0]));
    if (storage_replace(TRUST_FILE, &updated, sizeof(updated)) != ESP_OK) {
        publish(service, "Could not delete device");
        return;
    }
    connection_t *link = connection_for(service, id);
    if (link) {
        close_wire(link);
    }
    portENTER_CRITICAL(&guard);
    service->trust = updated;
    for (unsigned i = 0; i < EASYMSG_HISTORY_LIMIT; ++i) {
        if (!strcmp(service->messages[i].peer, id)) {
            memset(&service->messages[i], 0, sizeof(service->messages[i]));
        }
    }
    portEXIT_CRITICAL(&guard);
    publish(service, "Device deleted");
}

static void run_command(service_t *service, const command_t *command)
{
    switch (command->type) {
    case EASYMSG_PAIR:
        if (!begin_pair(service, &command->peer)) {
            publish(service, service->trust.count == EASYMSG_TRUST_LIMIT ? "Device list is full" : "Pairing unavailable");
        }
        break;
    case EASYMSG_APPROVE:
        approve(service);
        break;
    case EASYMSG_DENY:
        forget_offer(service);
        publish(service, "Pairing cancelled");
        break;
    case EASYMSG_CONNECT:
        connect_peer(service, &command->peer, true);
        break;
    case EASYMSG_SEND:
    case EASYMSG_RETRY:
        send_message(service, &command->peer, command->type == EASYMSG_SEND ? command->text : NULL);
        break;
    case EASYMSG_REMOVE:
        remove_peer(service, command->peer.id);
        break;
    }
}

static void reconnect_known(service_t *service, int64_t now)
{
    if (now < service->next_probe || !service->trust.count || !connection_for(service, NULL) || !service->local_id[0]) {
        return;
    }
    service->next_probe = now + 5000000;
    for (unsigned i = 0; i < service->trust.count; ++i) {
        service->probe_index %= service->trust.count;
        const easymsg_peer_t *candidate = &service->trust.peers[service->probe_index++];
        easymsg_peer_t route;
        if (!connection_for(service, candidate->id) && known_route(candidate, &route)) {
            connect_peer(service, &route, false);
            break;
        }
    }
}

static void poll_connection(service_t *service, connection_t *link)
{
    if (!link->wire) {
        return;
    }
    cJSON *payload = NULL;
    int available = easymsg_wire_poll(link->wire, &payload);
    int64_t now = esp_timer_get_time();
    if (available == 1) {
        link->last_read = now;
        if (!receive_message(service, link, payload)) {
            drop_wire(service, link, "Unsupported or invalid message");
        }
        cJSON_Delete(payload);
    } else if (available < 0) {
        drop_wire(service, link, "Disconnected");
    } else if (easymsg_wire_heartbeat(link->wire) && now >= link->next_ping) {
        if (now - link->last_read >= PEER_TIMEOUT_US || !send_type(link, "ping", NULL, NULL)) {
            drop_wire(service, link, "Disconnected");
        } else {
            link->next_ping = now + HEARTBEAT_US;
        }
    }
    if (link->awaiting[0] && now >= link->ack_deadline) {
        link->awaiting[0] = '\0';
        publish(service, "No receipt; retry message");
    }
}

static void run(void *context)
{
    service_t *service = context;
    read_storage(service);
    publish(service, service->storage_ok ? NULL : "EasyMsg storage unavailable");
    while (!atomic_load(&service->stop)) {
        wifi_ipv4_t network = {0};
        bool online = wifi_service_local_ipv4(&network);
        if (service->network.address != network.address || service->network.netmask != network.netmask) {
            if (service->listener >= 0) {
                close(service->listener);
                service->listener = -1;
            }
            forget_offer(service);
            for (unsigned i = 0; i < EASYMSG_CONNECTION_LIMIT; ++i) {
                close_wire(&service->links[i]);
            }
            service->next_probe = 0;
            publish(service, online ? NULL : "Wi-Fi disconnected");
            service->network = network;
        }
        if (online && !service->local_id[0]) {
            easymsg_read_public_identity(service->local_id, service->local_public);
        }
        if (online && service->listener < 0) {
            service->listener = listener(network.address);
        }
        command_t command;
        pair_packet_t packet;
        portENTER_CRITICAL(&guard);
        bool command_pending = service->command_pending;
        if (command_pending) {
            command = service->command;
            memset(&service->command, 0, sizeof(service->command));
            service->command_pending = false;
        }
        bool packet_pending = service->incoming.address != 0;
        if (packet_pending) {
            packet = service->incoming;
            service->incoming.address = 0;
        }
        portEXIT_CRITICAL(&guard);
        if (command_pending) {
            run_command(service, &command);
            mbedtls_platform_zeroize(&command, sizeof(command));
        }
        if (packet_pending) {
            receive_pair(service, &packet);
        }
        int64_t now = esp_timer_get_time();
        if (service->pair_deadline && now >= service->pair_deadline) {
            forget_offer(service);
            publish(service, "Pairing expired");
        } else if (service->pair_repeats && now >= service->repeat_at) {
            send_pair_packet(service);
        }
        if (service->listener >= 0) {
            accept_connection(service);
            reconnect_known(service, now);
        }
        for (unsigned i = 0; i < EASYMSG_CONNECTION_LIMIT; ++i) {
            poll_connection(service, &service->links[i]);
        }
        vTaskDelay(pdMS_TO_TICKS(30));
    }
    for (unsigned i = 0; i < EASYMSG_CONNECTION_LIMIT; ++i) {
        close_wire(&service->links[i]);
    }
    if (service->listener >= 0) {
        close(service->listener);
    }
    portENTER_CRITICAL(&guard);
    active = NULL;
    portEXIT_CRITICAL(&guard);
    mbedtls_platform_zeroize(service, sizeof(*service));
    free(service);
    xSemaphoreGive(stopped);
    vTaskDelete(NULL);
}

esp_err_t easymsg_service_start(void)
{
    service_t *service = calloc(1, sizeof(*service));
    if (!service) {
        return ESP_ERR_NO_MEM;
    }
    service->listener = -1;
    atomic_init(&service->stop, false);
    stopped = xSemaphoreCreateBinaryStatic(&stopped_buffer);
    portENTER_CRITICAL(&guard);
    active = service;
    portEXIT_CRITICAL(&guard);
    if (xTaskCreate(run, "easymsg-tcp", 11264, service, tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        portENTER_CRITICAL(&guard);
        active = NULL;
        portEXIT_CRITICAL(&guard);
        free(service);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

void easymsg_service_stop(void)
{
    portENTER_CRITICAL(&guard);
    service_t *service = active;
    if (service) {
        atomic_store(&service->stop, true);
    }
    portEXIT_CRITICAL(&guard);
    if (service) {
        xSemaphoreTake(stopped, portMAX_DELAY);
    }
}

void easymsg_service_snapshot(easymsg_snapshot_t *snapshot)
{
    portENTER_CRITICAL(&guard);
    *snapshot = active ? active->view : (easymsg_snapshot_t){0};
    portEXIT_CRITICAL(&guard);
}

bool easymsg_service_trusted(unsigned index, easymsg_peer_t *peer)
{
    portENTER_CRITICAL(&guard);
    bool valid = active && index < active->trust.count;
    if (valid) {
        *peer = active->trust.peers[index];
    }
    portEXIT_CRITICAL(&guard);
    return valid;
}

bool easymsg_service_read(const char *id, unsigned newest, easymsg_message_t *message)
{
    bool found = false;
    portENTER_CRITICAL(&guard);
    uint32_t before = 0;
    for (unsigned n = 0; active && n <= newest; ++n) {
        const easymsg_message_t *best = NULL;
        for (unsigned i = 0; i < EASYMSG_HISTORY_LIMIT; ++i) {
            const easymsg_message_t *item = &active->messages[i];
            if (item->order && (!before || item->order < before) && (!best || item->order > best->order) &&
                !strcmp(id, item->peer)) {
                best = item;
            }
        }
        if (!best) {
            break;
        }
        before = best->order;
        if (n == newest) {
            *message = *best;
            found = true;
        }
    }
    portEXIT_CRITICAL(&guard);
    return found;
}

bool easymsg_service_action(easymsg_action_t action, const easymsg_peer_t *peer, const char *text)
{
    if (text && strlen(text) > EASYMSG_TEXT_LIMIT) {
        return false;
    }
    portENTER_CRITICAL(&guard);
    bool posted = active && !active->command_pending;
    if (posted) {
        active->command = (command_t){.type = action};
        if (peer) {
            active->command.peer = *peer;
        }
        if (text) {
            strcpy(active->command.text, text);
        }
        if (action == EASYMSG_SEND) {
            active->view.send_saved = 0;
        }
        active->command_pending = true;
    }
    portEXIT_CRITICAL(&guard);
    return posted;
}

void easymsg_service_pair_packet(const char *packet, size_t length, uint32_t address)
{
    if (!length || length > PAIR_PACKET_LIMIT || memchr(packet, '\0', length)) {
        return;
    }
    portENTER_CRITICAL(&guard);
    if (active && !active->incoming.address) {
        memcpy(active->incoming.data, packet, length);
        active->incoming.data[length] = '\0';
        active->incoming.address = address;
    }
    portEXIT_CRITICAL(&guard);
}
