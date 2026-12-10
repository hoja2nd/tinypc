#include "easymsg_identity.h"
#include "easymsg_crypto.h"

#include <stdbool.h>
#include <string.h>
#include "esp_random.h"
#include "mbedtls/base64.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"

typedef struct {
    uint8_t version;
    char id[EASYMSG_ID_BYTES];
    uint8_t private_key[32];
    uint8_t public_key[32];
} identity_t;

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

    return easymsg_keypair(identity->private_key, identity->public_key);
}

static esp_err_t load(identity_t *identity, bool create)
{
    nvs_handle_t nvs;
    esp_err_t result = nvs_open_from_partition("tinypc_nvs", "easymsg", create ? NVS_READWRITE : NVS_READONLY, &nvs);
    if (result != ESP_OK) {
        return result;
    }
    size_t bytes = sizeof(*identity);
    result = nvs_get_blob(nvs, "identity_v1", identity, &bytes);
    if (result == ESP_ERR_NVS_NOT_FOUND && create) {
        result = generate(identity) ? nvs_set_blob(nvs, "identity_v1", identity, sizeof(*identity)) : ESP_FAIL;
        if (result == ESP_OK) {
            result = nvs_commit(nvs);
        }
    }
    if (result == ESP_OK && (bytes != sizeof(*identity) || identity->version != 1 || identity->id[32] ||
                            strspn(identity->id, "0123456789abcdef") != 32)) {
        result = ESP_ERR_INVALID_STATE;
    }
    nvs_close(nvs);
    return result;
}

static esp_err_t public_identity(char id[EASYMSG_ID_BYTES], char *public_key, bool create)
{
    identity_t identity = {0};
    esp_err_t result = load(&identity, create);
    if (result == ESP_OK) {
        size_t encoded = 0;
        if (mbedtls_base64_encode((unsigned char *)public_key, EASYMSG_PUBLIC_BASE64_BYTES, &encoded,
                                  identity.public_key, sizeof(identity.public_key)) != 0) {
            result = ESP_ERR_INVALID_STATE;
        } else {
            memcpy(id, identity.id, sizeof(identity.id));
        }
    }
    mbedtls_platform_zeroize(&identity, sizeof(identity));
    return result;
}

esp_err_t easymsg_public_identity(char id[EASYMSG_ID_BYTES], char public_key[EASYMSG_PUBLIC_BASE64_BYTES])
{
    return public_identity(id, public_key, true);
}

esp_err_t easymsg_read_public_identity(char id[EASYMSG_ID_BYTES], char public_key[EASYMSG_PUBLIC_BASE64_BYTES])
{
    return public_identity(id, public_key, false);
}

esp_err_t easymsg_identity_shared(const uint8_t remote[32], uint8_t shared[32])
{
    identity_t identity = {0};
    esp_err_t result = load(&identity, false);
    if (result == ESP_OK && !easymsg_x25519(identity.private_key, remote, shared)) {
        result = ESP_ERR_INVALID_ARG;
    }
    mbedtls_platform_zeroize(&identity, sizeof(identity));
    return result;
}
