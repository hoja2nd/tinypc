#pragma once

#include <stdint.h>
#include "esp_err.h"

enum { EASYMSG_ID_BYTES = 33, EASYMSG_PUBLIC_BASE64_BYTES = 45 };

// Generate the identity only with the Wi-Fi radio active. Return public fields only.
esp_err_t easymsg_public_identity(char id[EASYMSG_ID_BYTES], char public_key[EASYMSG_PUBLIC_BASE64_BYTES]);
esp_err_t easymsg_read_public_identity(char id[EASYMSG_ID_BYTES], char public_key[EASYMSG_PUBLIC_BASE64_BYTES]);
esp_err_t easymsg_identity_shared(const uint8_t remote[32], uint8_t shared[32]);
