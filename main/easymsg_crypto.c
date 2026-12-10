#include "easymsg_crypto.h"

#include <stdio.h>
#include <string.h>
#include "esp_random.h"
#include "mbedtls/base64.h"
#include "mbedtls/ecdh.h"
#include "mbedtls/gcm.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"

static int random_bytes(void *context, unsigned char *bytes, size_t length)
{
    esp_fill_random(bytes, length);
    return 0;
}

bool easymsg_keypair(uint8_t private_key[32], uint8_t public_key[32])
{
    mbedtls_ecp_keypair key;
    mbedtls_ecp_keypair_init(&key);
    size_t a = 0, b = 0;
    bool ok = !mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_CURVE25519, &key, random_bytes, NULL) &&
              !mbedtls_ecp_write_key_ext(&key, &a, private_key, 32) &&
              !mbedtls_ecp_write_public_key(&key, MBEDTLS_ECP_PF_UNCOMPRESSED, &b, public_key, 32) &&
              a == 32 && b == 32;
    mbedtls_ecp_keypair_free(&key);
    return ok;
}

bool easymsg_x25519(const uint8_t private_key[32], const uint8_t remote[32], uint8_t shared[32])
{
    mbedtls_ecp_group group;
    mbedtls_ecp_point point;
    mbedtls_mpi scalar, secret;
    mbedtls_ecp_group_init(&group);
    mbedtls_ecp_point_init(&point);
    mbedtls_mpi_init(&scalar);
    mbedtls_mpi_init(&secret);
    bool ok = !mbedtls_ecp_group_load(&group, MBEDTLS_ECP_DP_CURVE25519) &&
              !mbedtls_ecp_point_read_binary(&group, &point, remote, 32) &&
              !mbedtls_mpi_read_binary_le(&scalar, private_key, 32) &&
              !mbedtls_ecdh_compute_shared(&group, &secret, &point, &scalar, random_bytes, NULL) &&
              mbedtls_mpi_cmp_int(&secret, 0) != 0 &&
              !mbedtls_mpi_write_binary_le(&secret, shared, 32);
    mbedtls_mpi_free(&secret);
    mbedtls_mpi_free(&scalar);
    mbedtls_ecp_point_free(&point);
    mbedtls_ecp_group_free(&group);
    return ok;
}

bool easymsg_to_base64(char *encoded, size_t capacity, const uint8_t *bytes, size_t length)
{
    size_t written;
    return !mbedtls_base64_encode((unsigned char *)encoded, capacity, &written, bytes, length);
}

bool easymsg_from_base64(uint8_t *bytes, size_t capacity, size_t *length, const char *encoded)
{
    return encoded && !mbedtls_base64_decode(bytes, capacity, length, (const unsigned char *)encoded, strlen(encoded));
}

bool easymsg_key_from_base64(const char *encoded, uint8_t key[32])
{
    char canonical[45];
    size_t length;
    return encoded && strlen(encoded) == 44 && easymsg_from_base64(key, 32, &length, encoded) && length == 32 &&
           easymsg_to_base64(canonical, sizeof(canonical), key, length) && !strcmp(canonical, encoded);
}

bool easymsg_seal(const uint8_t key[32], const char *clear, uint8_t *box, size_t capacity, size_t *length)
{
    size_t bytes = strlen(clear);
    if (capacity < EASYMSG_BOX_OVERHEAD || bytes > capacity - EASYMSG_BOX_OVERHEAD) {
        return false;
    }
    esp_fill_random(box, 12);
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    bool ok = !mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) &&
              !mbedtls_gcm_crypt_and_tag(&gcm, MBEDTLS_GCM_ENCRYPT, bytes, box, 12, NULL, 0,
                                        (const unsigned char *)clear, box + 12, 16, box + 12 + bytes);
    mbedtls_gcm_free(&gcm);
    *length = bytes + EASYMSG_BOX_OVERHEAD;
    return ok;
}

bool easymsg_unseal(const uint8_t key[32], const uint8_t *box, size_t length, char *clear, size_t capacity)
{
    if (length <= EASYMSG_BOX_OVERHEAD || length - EASYMSG_BOX_OVERHEAD >= capacity) {
        return false;
    }
    size_t bytes = length - EASYMSG_BOX_OVERHEAD;
    mbedtls_gcm_context gcm;
    mbedtls_gcm_init(&gcm);
    bool ok = !mbedtls_gcm_setkey(&gcm, MBEDTLS_CIPHER_ID_AES, key, 256) &&
              !mbedtls_gcm_auth_decrypt(&gcm, bytes, box, 12, NULL, 0, box + 12 + bytes, 16, box + 12,
                                        (unsigned char *)clear);
    mbedtls_gcm_free(&gcm);
    clear[bytes] = '\0';
    return ok && memchr(clear, '\0', bytes) == NULL;
}

bool easymsg_mac(const uint8_t key[32], const void *data, size_t length, uint8_t digest[32])
{
    const mbedtls_md_info_t *sha256 = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return !mbedtls_md_hmac(sha256, key, 32, data, length, digest);
}

bool easymsg_pair_code(const uint8_t shared[32], const char *local, const char *remote, char code[7])
{
    uint8_t input[32 + 33 + 65 + sizeof("easymsg-nearby-pair-v1")];
    bool local_first = strcmp(local, remote) < 0;
    memcpy(input, shared, 32);
    int written = snprintf((char *)input + 32, sizeof(input) - 32, "%s|%seasymsg-nearby-pair-v1",
                           local_first ? local : remote, local_first ? remote : local);
    uint8_t digest[32];
    const mbedtls_md_info_t *sha256 = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    bool ok = written >= 0 && written < sizeof(input) - 32 &&
              !mbedtls_md(sha256, input, 32 + written, digest);
    mbedtls_platform_zeroize(input, sizeof(input));
    if (ok) {
        uint32_t number = ((uint32_t)(digest[0] & 127) << 24) | ((uint32_t)digest[1] << 16) |
                          ((uint32_t)digest[2] << 8) | digest[3];
        snprintf(code, 7, "%06u", (unsigned)(number % 1000000));
    }
    mbedtls_platform_zeroize(digest, sizeof(digest));
    return ok;
}
