#pragma once

#include <stddef.h>
#include "easymsg_discovery.h"

enum { EASYMSG_TEXT_LIMIT = 768, EASYMSG_TRUST_LIMIT = 6, EASYMSG_HISTORY_LIMIT = 12, EASYMSG_CONNECTION_LIMIT = 2 };

typedef enum {
    EASYMSG_RECEIVED, EASYMSG_PENDING, EASYMSG_DELIVERED, EASYMSG_SENT_UNCONFIRMED,
} easymsg_delivery_t;

typedef struct {
    char peer[65];
    char id[65];
    char text[EASYMSG_TEXT_LIMIT + 1];
    uint32_t order;
    easymsg_delivery_t delivery;
} easymsg_message_t;

typedef struct {
    easymsg_peer_t pairing;
    char code[7];
    char connected[EASYMSG_CONNECTION_LIMIT][65];
    const char *notice;
    unsigned trusted;
    int send_saved;
} easymsg_snapshot_t;

typedef enum { EASYMSG_PAIR, EASYMSG_APPROVE, EASYMSG_DENY, EASYMSG_CONNECT, EASYMSG_SEND, EASYMSG_RETRY,
               EASYMSG_REMOVE } easymsg_action_t;

esp_err_t easymsg_service_start(void);
void easymsg_service_stop(void);
void easymsg_service_snapshot(easymsg_snapshot_t *snapshot);
bool easymsg_service_trusted(unsigned index, easymsg_peer_t *peer);
bool easymsg_service_read(const char *id, unsigned newest, easymsg_message_t *message);
bool easymsg_service_action(easymsg_action_t action, const easymsg_peer_t *peer, const char *text);
void easymsg_service_pair_packet(const char *packet, size_t length, uint32_t address);
