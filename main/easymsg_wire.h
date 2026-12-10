#pragma once

#include <stdatomic.h>
#include "cJSON.h"
#include "easymsg_discovery.h"

typedef struct easymsg_wire easymsg_wire_t;
typedef bool (*easymsg_trusted_lookup_t)(const char *id, easymsg_peer_t *peer);

const char *easymsg_json_string(const cJSON *object, const char *name);
cJSON *easymsg_json_parse(const char *line);
bool easymsg_valid_id(const char *id);
easymsg_wire_t *easymsg_wire_open(int fd, const atomic_bool *stop);
void easymsg_wire_close(easymsg_wire_t *wire);
bool easymsg_wire_authenticate(easymsg_wire_t *wire, const char *id, const char *public_key,
                               const char *expected_id, easymsg_trusted_lookup_t lookup);
const easymsg_peer_t *easymsg_wire_peer(const easymsg_wire_t *wire);
bool easymsg_wire_acks(const easymsg_wire_t *wire);
bool easymsg_wire_heartbeat(const easymsg_wire_t *wire);
bool easymsg_wire_send(easymsg_wire_t *wire, const cJSON *payload);
// A poll returns 0 without a complete line, 1 with a payload, or -1 on a closed/invalid session.
int easymsg_wire_poll(easymsg_wire_t *wire, cJSON **payload);
