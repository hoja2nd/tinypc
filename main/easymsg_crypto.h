#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

enum { EASYMSG_SECRET_BYTES = 32, EASYMSG_BOX_OVERHEAD = 28 };

bool easymsg_keypair(uint8_t private_key[32], uint8_t public_key[32]);
bool easymsg_x25519(const uint8_t private_key[32], const uint8_t remote[32], uint8_t shared[32]);
bool easymsg_to_base64(char *encoded, size_t capacity, const uint8_t *bytes, size_t length);
bool easymsg_from_base64(uint8_t *bytes, size_t capacity, size_t *length, const char *encoded);
bool easymsg_key_from_base64(const char *encoded, uint8_t key[32]);
bool easymsg_seal(const uint8_t key[32], const char *clear, uint8_t *box, size_t capacity, size_t *length);
bool easymsg_unseal(const uint8_t key[32], const uint8_t *box, size_t length, char *clear, size_t capacity);
bool easymsg_mac(const uint8_t key[32], const void *data, size_t length, uint8_t digest[32]);
bool easymsg_pair_code(const uint8_t shared[32], const char *local, const char *remote, char code[7]);
