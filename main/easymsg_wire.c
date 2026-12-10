#include "easymsg_wire.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "easymsg_crypto.h"
#include "easymsg_identity.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "mbedtls/constant_time.h"
#include "mbedtls/platform_util.h"

enum { CLEAR_LIMIT = 2560, BOX_LIMIT = CLEAR_LIMIT + EASYMSG_BOX_OVERHEAD,
       LINE_LIMIT = ((BOX_LIMIT + 2) / 3) * 4 + 40, SECURE_TIMEOUT_US = 2000000 };

struct easymsg_wire {
    int fd;
    const atomic_bool *stop;
    easymsg_peer_t peer;
    bool ack;
    bool heartbeat;
    uint32_t sent;
    uint32_t received;
    size_t line_size;
    int64_t line_started;
    size_t next;
    size_t end;
    uint8_t key[32];
    char incoming[384];
    char received_line[LINE_LIMIT];
    char line[LINE_LIMIT];
    char clear[CLEAR_LIMIT + 1];
    uint8_t box[BOX_LIMIT];
};

const char *easymsg_json_string(const cJSON *object, const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, name));
}

cJSON *easymsg_json_parse(const char *line)
{
    bool quoted = false;
    unsigned depth = 0;
    for (const char *p = line; *p; ++p) {
        if (quoted && *p == '\\' && p[1]) {
            if (!strncmp(p + 1, "u0000", 5)) {
                return NULL;
            }
            ++p;
        } else if (*p == '"') {
            quoted = !quoted;
        } else if (!quoted && (*p == '{' || *p == '[')) {
            if (++depth > 8) {
                return NULL;
            }
        } else if (!quoted && (*p == '}' || *p == ']')) {
            if (!depth) {
                return NULL;
            }
            --depth;
        }
    }
    cJSON *root = cJSON_ParseWithOpts(line, NULL, true);
    if (!cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    return root;
}

bool easymsg_valid_id(const char *id)
{
    static const char allowed[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    return id && *id && strlen(id) <= 64 && strspn(id, allowed) == strlen(id);
}

static bool typed(const cJSON *object, const char *type)
{
    const char *value = easymsg_json_string(object, "type");
    return value && !strcmp(value, type);
}

easymsg_wire_t *easymsg_wire_open(int fd, const atomic_bool *stop)
{
    easymsg_wire_t *wire = calloc(1, sizeof(*wire));
    if (!wire || fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
        free(wire);
        close(fd);
        return NULL;
    }
    wire->fd = fd;
    wire->stop = stop;
    return wire;
}

void easymsg_wire_close(easymsg_wire_t *wire)
{
    if (wire) {
        close(wire->fd);
        mbedtls_platform_zeroize(wire, sizeof(*wire));
        free(wire);
    }
}

static int wait_socket(easymsg_wire_t *wire, bool reading, int64_t deadline)
{
    while (!atomic_load(wire->stop)) {
        int64_t remaining = deadline - esp_timer_get_time();
        if (remaining <= 0) {
            return 0;
        }
        struct timeval tv = {.tv_usec = remaining > 50000 ? 50000 : remaining};
        fd_set fds;
        FD_ZERO(&fds);
        FD_SET(wire->fd, &fds);
        int ready = select(wire->fd + 1, reading ? &fds : NULL, reading ? NULL : &fds, NULL, &tv);
        if (ready || atomic_load(wire->stop)) {
            return ready;
        }
    }
    return -1;
}

static bool send_line(easymsg_wire_t *wire, int length, int64_t deadline)
{
    if (length <= 0 || length >= sizeof(wire->line)) {
        return false;
    }
    for (int sent = 0; sent < length;) {
        if (wait_socket(wire, false, deadline) != 1) {
            return false;
        }
        int bytes = send(wire->fd, wire->line + sent, length - sent, 0);
        if (bytes > 0) {
            sent += bytes;
        } else if (bytes == 0 || (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
            return false;
        }
    }
    return true;
}

static int read_line(easymsg_wire_t *wire, int64_t deadline, size_t limit)
{
    const int64_t now = esp_timer_get_time();
    if (wire->line_size && now - wire->line_started > SECURE_TIMEOUT_US) {
        return -1;
    }
    while (!atomic_load(wire->stop)) {
        if (wire->next == wire->end) {
            int ready = wait_socket(wire, true, deadline);
            if (ready <= 0) {
                return ready;
            }
            int length = recv(wire->fd, wire->incoming, sizeof(wire->incoming), 0);
            if (length <= 0) {
                return length < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
            }
            wire->next = 0;
            wire->end = length;
        }
        char byte = wire->incoming[wire->next++];
        if (byte == '\n') {
            wire->received_line[wire->line_size] = '\0';
            wire->line_size = 0;
            return 1;
        }
        if (!byte || wire->line_size == limit) {
            return -1;
        }
        if (!wire->line_size) {
            wire->line_started = esp_timer_get_time();
        }
        wire->received_line[wire->line_size++] = byte;
    }
    return -1;
}

static cJSON *handshake_receive(easymsg_wire_t *wire, const char *type, int64_t deadline)
{
    if (read_line(wire, deadline, 1024) != 1) {
        return NULL;
    }
    cJSON *object = easymsg_json_parse(wire->received_line);
    if (typed(object, type)) {
        return object;
    }
    cJSON_Delete(object);
    return NULL;
}

static bool capability(const cJSON *values, const char *name)
{
    const cJSON *value;
    cJSON_ArrayForEach(value, values) {
        const char *text = cJSON_GetStringValue(value);
        if (text && !strcmp(text, name)) {
            return true;
        }
    }
    return false;
}

typedef struct {
    const char *id;
    const char *public_key;
    const char *ephemeral;
    const char *nonce;
} hello_t;

static bool session_keys(easymsg_wire_t *wire, const hello_t *local, const hello_t *remote,
                         const uint8_t ephemeral_secret[32], uint8_t auth[32])
{
    const hello_t *first = strcmp(local->id, remote->id) < 0 ? local : remote;
    const hello_t *second = first == local ? remote : local;
    char material[sizeof("easymsg-session-v3") - 1 + 32 + 500] = "easymsg-session-v3";
    size_t prefix = strlen(material);
    memcpy(material + prefix, ephemeral_secret, 32);
    prefix += 32;
    int length = snprintf(material + prefix, sizeof(material) - prefix,
                          "[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]",
                          first->id, first->public_key, first->ephemeral, first->nonce,
                          second->id, second->public_key, second->ephemeral, second->nonce);
    uint8_t shared[32], master[32];
    bool ok = length > 0 && length < sizeof(material) - prefix &&
              easymsg_identity_shared(wire->peer.public_key, shared) == ESP_OK &&
              easymsg_mac(shared, material, prefix + length, master) &&
              easymsg_mac(master, "easymsg-auth-key-v3", sizeof("easymsg-auth-key-v3") - 1, auth) &&
              easymsg_mac(master, "easymsg-transport-key-v3", sizeof("easymsg-transport-key-v3") - 1, wire->key);
    mbedtls_platform_zeroize(shared, sizeof(shared));
    mbedtls_platform_zeroize(master, sizeof(master));
    mbedtls_platform_zeroize(material, sizeof(material));
    return ok;
}

static bool proof(const uint8_t auth[32], const char *label, const hello_t *from, const hello_t *to, uint8_t mac[32])
{
    char data[256];
    int length = snprintf(data, sizeof(data), "[\"%s\",\"%s\",\"%s\",\"%s\",\"%s\"]",
                          label, from->id, to->id, from->nonce, to->nonce);
    return length > 0 && length < sizeof(data) && easymsg_mac(auth, data, length, mac);
}

static bool exchange(easymsg_wire_t *wire, const char *type, const char *label,
                     const hello_t *local, const hello_t *remote, const uint8_t auth[32], int64_t deadline)
{
    uint8_t local_proof[32], remote_proof[32], expected[32];
    char encoded[45];
    if (!proof(auth, label, local, remote, local_proof) ||
        !easymsg_to_base64(encoded, sizeof(encoded), local_proof, sizeof(local_proof))) {
        return false;
    }
    int length = snprintf(wire->line, sizeof(wire->line), "{\"type\":\"%s\",\"proof\":\"%s\"}\n", type, encoded);
    if (!send_line(wire, length, deadline)) {
        return false;
    }
    cJSON *reply = handshake_receive(wire, type, deadline);
    bool ok = easymsg_key_from_base64(easymsg_json_string(reply, "proof"), remote_proof) &&
              proof(auth, label, remote, local, expected) && !mbedtls_ct_memcmp(remote_proof, expected, 32);
    cJSON_Delete(reply);
    return ok;
}

bool easymsg_wire_authenticate(easymsg_wire_t *wire, const char *id, const char *public_key,
                               const char *expected_id, easymsg_trusted_lookup_t lookup)
{
    uint8_t ephemeral_private[32], scratch[32], remote_key[32], ephemeral_secret[32], auth[32];
    char nonce[45], ephemeral[45];
    esp_fill_random(scratch, sizeof(scratch));
    bool ok = easymsg_to_base64(nonce, sizeof(nonce), scratch, 32) &&
              easymsg_keypair(ephemeral_private, scratch) && easymsg_to_base64(ephemeral, sizeof(ephemeral), scratch, 32);
    const hello_t local = {id, public_key, ephemeral, nonce};
    cJSON *reply = NULL;
    if (ok) {
        int64_t deadline = esp_timer_get_time() + 5000000;
        int length = snprintf(wire->line, sizeof(wire->line),
            "{\"type\":\"hello\",\"app\":\"easymsg\",\"v\":3,\"capabilities\":[\"delivery_ack\",\"heartbeat\"],"
            "\"deviceId\":\"%s\",\"publicKey\":\"%s\",\"ephemeralPublicKey\":\"%s\",\"nonce\":\"%s\"}\n",
            id, public_key, ephemeral, nonce);
        if (send_line(wire, length, deadline)) {
            reply = handshake_receive(wire, "hello", deadline);
        }
        const hello_t remote = {easymsg_json_string(reply, "deviceId"), easymsg_json_string(reply, "publicKey"),
            easymsg_json_string(reply, "ephemeralPublicKey"), easymsg_json_string(reply, "nonce")};
        const char *app = easymsg_json_string(reply, "app");
        const cJSON *version = cJSON_GetObjectItemCaseSensitive(reply, "v");
        const cJSON *capabilities = cJSON_GetObjectItemCaseSensitive(reply, "capabilities");
        ok = app && !strcmp(app, "easymsg") && cJSON_IsNumber(version) && version->valuedouble == 3 &&
             cJSON_IsArray(capabilities) && cJSON_GetArraySize(capabilities) <= 8 &&
             easymsg_valid_id(remote.id) && strcmp(id, remote.id) &&
             (!expected_id || !strcmp(expected_id, remote.id)) && lookup(remote.id, &wire->peer) &&
             easymsg_key_from_base64(remote.public_key, scratch) &&
             !mbedtls_ct_memcmp(scratch, wire->peer.public_key, 32) &&
             easymsg_key_from_base64(remote.nonce, scratch) && easymsg_key_from_base64(remote.ephemeral, remote_key) &&
             easymsg_x25519(ephemeral_private, remote_key, ephemeral_secret) &&
             session_keys(wire, &local, &remote, ephemeral_secret, auth) &&
             exchange(wire, "auth", "easymsg-auth-v3", &local, &remote, auth, deadline) &&
             exchange(wire, "ready", "easymsg-ready-v3", &local, &remote, auth, deadline);
        wire->ack = ok && capability(capabilities, "delivery_ack");
        wire->heartbeat = ok && capability(capabilities, "heartbeat");
    }
    cJSON_Delete(reply);
    mbedtls_platform_zeroize(ephemeral_private, sizeof(ephemeral_private));
    mbedtls_platform_zeroize(ephemeral_secret, sizeof(ephemeral_secret));
    mbedtls_platform_zeroize(auth, sizeof(auth));
    return ok;
}

const easymsg_peer_t *easymsg_wire_peer(const easymsg_wire_t *wire)
{
    return wire ? &wire->peer : NULL;
}

bool easymsg_wire_acks(const easymsg_wire_t *wire)
{
    return wire->ack;
}

bool easymsg_wire_heartbeat(const easymsg_wire_t *wire)
{
    return wire->heartbeat;
}

bool easymsg_wire_send(easymsg_wire_t *wire, const cJSON *payload)
{
    cJSON *frame = cJSON_CreateObject();
    bool built = frame && cJSON_AddNumberToObject(frame, "seq", wire->sent) &&
                 cJSON_AddItemReferenceToObject(frame, "payload", (cJSON *)payload) &&
                 cJSON_PrintPreallocated(frame, wire->clear, sizeof(wire->clear), false);
    cJSON_Delete(frame);
    size_t bytes;
    static const char prefix[] = "{\"type\":\"secure\",\"box\":\"";
    size_t head = sizeof(prefix) - 1;
    bool ok = built && easymsg_seal(wire->key, wire->clear, wire->box, sizeof(wire->box), &bytes) &&
              easymsg_to_base64(wire->line + head, sizeof(wire->line) - head - 4, wire->box, bytes);
    mbedtls_platform_zeroize(wire->clear, sizeof(wire->clear));
    if (!ok || wire->sent == UINT32_MAX) {
        return false;
    }
    memcpy(wire->line, prefix, head);
    size_t length = strlen(wire->line);
    memcpy(wire->line + length, "\"}\n", 4);
    if (!send_line(wire, length + 3, esp_timer_get_time() + SECURE_TIMEOUT_US)) {
        return false;
    }
    ++wire->sent;
    return true;
}

int easymsg_wire_poll(easymsg_wire_t *wire, cJSON **payload)
{
    int state = read_line(wire, esp_timer_get_time() + 20000, sizeof(wire->received_line) - 1);
    if (state != 1) {
        return state;
    }
    cJSON *envelope = easymsg_json_parse(wire->received_line);
    size_t bytes;
    bool ok = typed(envelope, "secure") &&
              easymsg_from_base64(wire->box, sizeof(wire->box), &bytes, easymsg_json_string(envelope, "box")) &&
              easymsg_unseal(wire->key, wire->box, bytes, wire->clear, sizeof(wire->clear));
    cJSON_Delete(envelope);
    cJSON *frame = ok ? easymsg_json_parse(wire->clear) : NULL;
    mbedtls_platform_zeroize(wire->clear, sizeof(wire->clear));
    const cJSON *seq = cJSON_GetObjectItemCaseSensitive(frame, "seq");
    cJSON *message = cJSON_GetObjectItemCaseSensitive(frame, "payload");
    ok = cJSON_IsNumber(seq) && seq->valuedouble == wire->received && wire->received < UINT32_MAX &&
         cJSON_IsObject(message);
    if (ok) {
        *payload = cJSON_DetachItemViaPointer(frame, message);
        ++wire->received;
    }
    cJSON_Delete(frame);
    return ok ? 1 : -1;
}
