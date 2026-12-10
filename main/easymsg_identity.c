#include "easymsg_identity.h"

#include <stdbool.h>
#include <string.h>
#include "esp_random.h"
#include "mbedtls/base64.h"
#include "mbedtls/ecp.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"

typedef struct {
    uint8_t version;
    char id[EASYMSG_ID_BYTES];
    uint8_t private_key[32];
    uint8_t public_key[32];
} identity_t;

static int random_bytes(void *context, unsigned char *bytes, size_t size)
{
    esp_fill_random(bytes, size);
    return 0;
}

static bool generate(identity_t *identity)
{
    static const char hex[] = "0123456789abcdef";
    uint8_t id[16];
    esp_fill_random(id, sizeof(id));
    for (unsigned i = 0; i < sizeof(id); ++i) {
        identity->id[2 * i] = hex[id[i] >> 4];
        identity->id[2 * i + 1] = hex[id[i] & 15];
    }
    identity->id[32] = '\0';
    identity->version = 1;

    mbedtls_ecp_keypair key;
    mbedtls_ecp_keypair_init(&key);
    size_t private_bytes = 0, public_bytes = 0;
    bool valid = mbedtls_ecp_gen_key(MBEDTLS_ECP_DP_CURVE25519, &key, random_bytes, NULL) == 0 &&
                 mbedtls_ecp_write_key_ext(&key, &private_bytes, identity->private_key, sizeof(identity->private_key)) == 0 &&
                 mbedtls_ecp_write_public_key(&key, MBEDTLS_ECP_PF_UNCOMPRESSED, &public_bytes,
                                             identity->public_key, sizeof(identity->public_key)) == 0 &&
                 private_bytes == sizeof(identity->private_key) && public_bytes == sizeof(identity->public_key);
    mbedtls_ecp_keypair_free(&key);
    return valid;
}

esp_err_t easymsg_public_identity(char id[EASYMSG_ID_BYTES], char public_key[EASYMSG_PUBLIC_BASE64_BYTES])
{
    nvs_handle_t nvs;
    esp_err_t result = nvs_open_from_partition("tinypc_nvs", "easymsg", NVS_READWRITE, &nvs);
    if (result != ESP_OK) {
        return result;
    }
    identity_t identity = {0};
    size_t bytes = sizeof(identity);
    result = nvs_get_blob(nvs, "identity_v1", &identity, &bytes);
    if (result == ESP_ERR_NVS_NOT_FOUND) {
        result = generate(&identity) ? nvs_set_blob(nvs, "identity_v1", &identity, sizeof(identity)) : ESP_FAIL;
        if (result == ESP_OK) {
            result = nvs_commit(nvs);
        }
    }
    if (result == ESP_OK) {
        size_t encoded = 0;
        if (bytes != sizeof(identity) || identity.version != 1 || identity.id[32] ||
            strspn(identity.id, "0123456789abcdef") != 32 ||
            mbedtls_base64_encode((unsigned char *)public_key, EASYMSG_PUBLIC_BASE64_BYTES, &encoded,
                                  identity.public_key, sizeof(identity.public_key)) != 0) {
            result = ESP_ERR_INVALID_STATE;
        } else {
            memcpy(id, identity.id, sizeof(identity.id));
        }
    }
    mbedtls_platform_zeroize(&identity, sizeof(identity));
    nvs_close(nvs);
    return result;
}
