#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

enum { EASYMSG_PEER_NAME_BYTES = 121 };
typedef struct {
    char id[65];
    char name[EASYMSG_PEER_NAME_BYTES];
    uint8_t public_key[32];
    uint32_t address;
} easymsg_peer_t;

esp_err_t easymsg_discovery_start(void);
void easymsg_discovery_stop(void);
unsigned easymsg_discovery_count(bool *listening);
bool easymsg_discovery_peer(unsigned index, easymsg_peer_t *peer);
