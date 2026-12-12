#include "wifi_service.h"

#include <string.h>
#include "button_events.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"
#include "system_clock.h"

enum {
    COMMAND_QUEUE_LENGTH = 10, CONFIG_VERSION = 1, CONNECT_TIMEOUT_MS = 15000, SCAN_TIMEOUT_MS = 10000,
    RSSI_SAMPLE_MS = 2000,
};

typedef struct {
    wifi_network_t network;
    char password[WIFI_PASSWORD_LIMIT + 1];
} credentials_t;

typedef struct {
    uint8_t version;
    uint8_t enabled;
    uint8_t count;
    credentials_t entries[WIFI_SAVED_LIMIT];
} saved_networks_t;

typedef enum {
    ENABLE, DISABLE, SUSPEND, GAME_SUSPEND, GAME_RESUME, SCAN, CONNECT, CONNECT_SAVED, FORGET, RETRY,
    SCAN_COMPLETE, DRIVER_DISCONNECT, DRIVER_GOT_IP,
} command_type_t;

typedef struct {
    command_type_t type;
    uint16_t status;
    credentials_t credentials;
} command_t;

static const char *TAG = "tinypc-wifi";
static QueueHandle_t commands;
static StaticQueue_t queue;
static uint8_t queue_storage[COMMAND_QUEUE_LENGTH * sizeof(command_t)];
static StaticSemaphore_t sleep_storage;
static SemaphoreHandle_t sleep_ready;
static portMUX_TYPE snapshot_lock = portMUX_INITIALIZER_UNLOCKED;
static wifi_snapshot_t published;

// Only the Wi-Fi task mutates driver state, profiles, and the live snapshot.
static wifi_snapshot_t current;
static saved_networks_t saved = {.version = CONFIG_VERSION};
static credentials_t target;
static nvs_handle_t nvs;
static bool nvs_ready;
static esp_netif_t *station;
static bool driver_initialized;
static bool events_initialized;
static bool connecting;
static bool switching;
static bool automatic;
static uint8_t retries;
static int64_t connect_deadline;
static int64_t scan_started;
static int64_t retry_at;

static void erase_secret(void *address, size_t size)
{
    volatile uint8_t *bytes = address;
    while (size--) {
        *bytes++ = 0;
    }
}

const char *wifi_service_status_label(wifi_status_t status)
{
    switch (status) {
    case WIFI_STATUS_OFF: return "Off";
    case WIFI_STATUS_IDLE: return "Not connected";
    case WIFI_STATUS_CONNECTING: return "Connecting";
    case WIFI_STATUS_CONNECTED: return "Connected";
    default: return "Unavailable";
    }
}

const char *wifi_service_security_label(uint8_t security)
{
    switch (security) {
    case WIFI_SECURITY_OPEN: return "Open";
    case WIFI_SECURITY_WPA: return "WPA";
    case WIFI_SECURITY_WPA2: return "WPA2";
    case WIFI_SECURITY_WPA3: return "WPA3";
    default: return "Unsupported";
    }
}

static uint8_t security_type(wifi_auth_mode_t auth)
{
    switch (auth) {
    case WIFI_AUTH_OPEN: return WIFI_SECURITY_OPEN;
    case WIFI_AUTH_WPA_PSK: return WIFI_SECURITY_WPA;
    case WIFI_AUTH_WPA2_PSK:
    case WIFI_AUTH_WPA_WPA2_PSK:
    case WIFI_AUTH_WPA2_WPA3_PSK: return WIFI_SECURITY_WPA2;
    case WIFI_AUTH_WPA3_PSK: return WIFI_SECURITY_WPA3;
    default: return WIFI_SECURITY_UNSUPPORTED;
    }
}

static wifi_auth_mode_t minimum_auth(uint8_t security)
{
    switch (security) {
    case WIFI_SECURITY_WPA: return WIFI_AUTH_WPA_PSK;
    case WIFI_SECURITY_WPA2: return WIFI_AUTH_WPA2_PSK;
    case WIFI_SECURITY_WPA3: return WIFI_AUTH_WPA3_PSK;
    default: return WIFI_AUTH_OPEN;
    }
}

static bool same_network(const wifi_network_t *left, const wifi_network_t *right)
{
    return left->security == right->security && strcmp(left->ssid, right->ssid) == 0;
}

static bool valid_network(const wifi_network_t *network)
{
    return network && network->security < WIFI_SECURITY_UNSUPPORTED && network->ssid[0] != '\0' &&
           memchr(network->ssid, '\0', sizeof(network->ssid)) != NULL;
}

static bool valid_credentials(const credentials_t *entry)
{
    if (!valid_network(&entry->network)) {
        return false;
    }
    size_t length = strnlen(entry->password, sizeof(entry->password));
    if (entry->network.security == WIFI_SECURITY_OPEN) {
        return length == 0;
    }
    if (length == WIFI_PASSWORD_LIMIT) {
        return strspn(entry->password, "0123456789abcdefABCDEF") == length;
    }
    if (length < 8 || length >= WIFI_PASSWORD_LIMIT) {
        return false;
    }
    for (size_t index = 0; index < length; ++index) {
        if ((unsigned char)entry->password[index] < 32 || (unsigned char)entry->password[index] > 126) {
            return false;
        }
    }
    return true;
}

static int saved_index(const wifi_network_t *network)
{
    for (uint8_t index = 0; index < saved.count; ++index) {
        if (same_network(network, &saved.entries[index].network)) {
            return index;
        }
    }
    return -1;
}

static void publish(void)
{
    current.saved_count = saved.count;
    for (uint8_t index = 0; index < saved.count; ++index) {
        current.saved[index] = saved.entries[index].network;
    }
    portENTER_CRITICAL(&snapshot_lock);
    published = current;
    portEXIT_CRITICAL(&snapshot_lock);
    button_events_notify_network();
}

void wifi_service_snapshot(wifi_snapshot_t *snapshot)
{
    portENTER_CRITICAL(&snapshot_lock);
    *snapshot = published;
    portEXIT_CRITICAL(&snapshot_lock);
}

wifi_status_t wifi_service_status(void)
{
    return wifi_service_link_status(NULL);
}

wifi_status_t wifi_service_link_status(int8_t *rssi)
{
    portENTER_CRITICAL(&snapshot_lock);
    wifi_status_t status = published.status;
    if (rssi) {
        *rssi = status == WIFI_STATUS_CONNECTED ? published.connected.rssi : 0;
    }
    portEXIT_CRITICAL(&snapshot_lock);
    return status;
}

bool wifi_service_local_ipv4(wifi_ipv4_t *ipv4)
{
    portENTER_CRITICAL(&snapshot_lock);
    *ipv4 = published.ipv4;
    bool connected = published.status == WIFI_STATUS_CONNECTED && ipv4->address && ipv4->netmask;
    portEXIT_CRITICAL(&snapshot_lock);
    return connected;
}

static void load_profiles(void)
{
    esp_err_t err = nvs_open_from_partition("tinypc_nvs", "wifi", NVS_READWRITE, &nvs);
    if (err != ESP_OK) {
        current.notice = "Wi-Fi settings unavailable";
        return;
    }
    nvs_ready = true;
    size_t size = sizeof(saved);
    err = nvs_get_blob(nvs, "profiles_v1", &saved, &size);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        return;
    }
    bool valid = err == ESP_OK && size == sizeof(saved) && saved.version == CONFIG_VERSION &&
                 saved.enabled <= 1 && saved.count <= WIFI_SAVED_LIMIT;
    for (uint8_t index = 0; valid && index < saved.count; ++index) {
        valid = valid_credentials(&saved.entries[index]);
    }
    if (!valid) {
        erase_secret(&saved, sizeof(saved));
        saved.version = CONFIG_VERSION;
        nvs_ready = false;
        current.notice = "Unable to read saved Wi-Fi";
    }
}

static bool store_profiles(void)
{
    if (!nvs_ready) {
        return false;
    }
    esp_err_t err = nvs_set_blob(nvs, "profiles_v1", &saved, sizeof(saved));
    return err == ESP_OK && nvs_commit(nvs) == ESP_OK;
}

static void remember_connection(void)
{
    int present = saved_index(&target.network);
    if (present == 0 && strcmp(target.password, saved.entries[0].password) == 0) {
        return;
    }
    saved_networks_t before = saved;
    unsigned shift = present >= 0 ? (unsigned)present : saved.count;
    if (shift == WIFI_SAVED_LIMIT) {
        current.notice = "Saved list full. Forget one.";
    } else {
        memmove(saved.entries + 1, saved.entries, shift * sizeof(saved.entries[0]));
        saved.entries[0] = target;
        saved.count += present < 0;
        if (!store_profiles()) {
            saved = before;
            current.notice = "Connection was not saved";
        }
    }
    erase_secret(&before, sizeof(before));
}

static void driver_event(void *context, esp_event_base_t base, int32_t id, void *data)
{
    command_t event = {0};
    if (base == WIFI_EVENT && id == WIFI_EVENT_SCAN_DONE) {
        event.type = SCAN_COMPLETE;
        event.status = ((const wifi_event_sta_scan_done_t *)data)->status;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        event.type = DRIVER_DISCONNECT;
        event.status = ((const wifi_event_sta_disconnected_t *)data)->reason;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        event.type = DRIVER_GOT_IP;
    } else {
        return;
    }
    if (xQueueSend(commands, &event, pdMS_TO_TICKS(100)) != pdTRUE && event.type == SCAN_COMPLETE) {
        esp_wifi_clear_ap_list();
    }
}

static void stop_radio(bool keep_station)
{
    system_clock_network(false);
    current.status = WIFI_STATUS_OFF;
    current.scanning = false;
    current.nearby_count = 0;
    current.connected = (wifi_network_t){0};
    connecting = false;
    switching = false;
    retry_at = 0;
    erase_secret(&target, sizeof(target));
    if (driver_initialized) {
        esp_wifi_stop();
        esp_wifi_deinit();
        driver_initialized = false;
    }
    if (station && !keep_station) {
        esp_netif_destroy_default_wifi(station);
        station = NULL;
    }
}

static esp_err_t prepare_events(void)
{
    if (events_initialized) {
        return ESP_OK;
    }
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        return err;
    }
    err = esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, driver_event, NULL);
    if (err == ESP_OK) {
        err = esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, driver_event, NULL);
        if (err != ESP_OK) {
            esp_event_handler_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, driver_event);
        }
    }
    events_initialized = err == ESP_OK;
    return err;
}

static bool start_radio(void)
{
    if (driver_initialized) {
        return true;
    }
    esp_log_level_set("wifi", ESP_LOG_WARN);
    esp_err_t err = prepare_events();
    if (err == ESP_OK) {
        if (!station) station = esp_netif_create_default_wifi_sta();
        wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
        config.nvs_enable = 0;
        err = station ? esp_wifi_init(&config) : ESP_ERR_NO_MEM;
    }
    if (err == ESP_OK) {
        driver_initialized = true;
        err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    }
    if (err == ESP_OK) {
        err = esp_wifi_set_mode(WIFI_MODE_STA);
    }
    if (err == ESP_OK) {
        err = esp_wifi_start();
    }
    if (err != ESP_OK) {
        stop_radio(false);
        current.notice = "Wi-Fi start failed";
        ESP_LOGW(TAG, "START_FAILED error=%s", esp_err_to_name(err));
        return false;
    }
    current.status = WIFI_STATUS_IDLE;
    current.notice = NULL;
    return true;
}

static void queue_retry(void);

static void launch_target(void)
{
    wifi_config_t config = {0};
    memcpy(config.sta.ssid, target.network.ssid, strlen(target.network.ssid));
    memcpy(config.sta.password, target.password, strlen(target.password));
    config.sta.threshold.authmode = minimum_auth(target.network.security);
    config.sta.threshold.rssi = -127;
    config.sta.pmf_cfg.capable = true;
    config.sta.pmf_cfg.required = target.network.security == WIFI_SECURITY_WPA3;
    esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &config);
    erase_secret(&config, sizeof(config));
    if (err == ESP_OK) {
        err = esp_wifi_connect();
    }
    connecting = err == ESP_OK;
    switching = false;
    current.status = connecting ? WIFI_STATUS_CONNECTING : WIFI_STATUS_IDLE;
    current.notice = connecting ? NULL : "Unable to start connection";
    if (connecting) {
        connect_deadline = esp_timer_get_time() + CONNECT_TIMEOUT_MS * 1000LL;
    } else {
        ESP_LOGW(TAG, "CONNECT_FAILED error=%s", esp_err_to_name(err));
        queue_retry();
    }
}

static void begin_connection(const credentials_t *requested, bool reconnect)
{
    if (!driver_initialized || current.scanning) {
        current.notice = "Wait for scan or enable Wi-Fi";
        return;
    }
    target = *requested;
    retry_at = 0;
    retries = 0;
    automatic = reconnect;
    if (switching) {
        return;
    }
    if (connecting || current.status == WIFI_STATUS_CONNECTED) {
        if (esp_wifi_disconnect() == ESP_OK) {
            system_clock_network(false);
            switching = true;
            connecting = false;
            current.status = WIFI_STATUS_CONNECTING;
            current.connected = (wifi_network_t){0};
            current.notice = NULL;
            connect_deadline = esp_timer_get_time() + 1000000;
            return;
        }
    }
    launch_target();
}

static void queue_retry(void)
{
    if (automatic && saved_index(&target.network) >= 0) {
        unsigned delay = 2U << (retries < 4 ? retries : 4);
        if (retries < 4) {
            ++retries;
        }
        retry_at = esp_timer_get_time() + delay * 1000000LL;
    }
}

static void disconnected(uint16_t reason)
{
    if (!driver_initialized) {
        return;
    }
    if (switching) {
        launch_target();
        return;
    }
    if (!connecting && current.status != WIFI_STATUS_CONNECTED) {
        return;
    }
    connecting = false;
    current.status = WIFI_STATUS_IDLE;
    current.connected = (wifi_network_t){0};
    system_clock_network(false);
    switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:
        current.notice = "Authentication timed out";
        queue_retry();
        break;
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        current.notice = "Authentication timed out";
        queue_retry();
        break;
    case WIFI_REASON_AUTH_FAIL:
        current.notice = "Authentication failed";
        break;
    case WIFI_REASON_NO_AP_FOUND:
        current.notice = "Network not found";
        queue_retry();
        break;
    case WIFI_REASON_NO_AP_FOUND_W_COMPATIBLE_SECURITY:
    case WIFI_REASON_NO_AP_FOUND_IN_AUTHMODE_THRESHOLD:
        current.notice = "Security mode changed";
        break;
    default:
        current.notice = "Connection lost";
        queue_retry();
        break;
    }
    ESP_LOGI(TAG, "DISCONNECTED reason=%u", reason);
}

static bool sample_signal(void)
{
    int rssi;
    if (esp_wifi_sta_get_rssi(&rssi) != ESP_OK || rssi < INT8_MIN || rssi >= 0 || rssi == current.connected.rssi) {
        return false;
    }
    current.connected.rssi = (int8_t)rssi;
    return true;
}

static void connected(void)
{
    if (!connecting && current.status != WIFI_STATUS_CONNECTED) {
        return;
    }
    esp_netif_ip_info_t ip = {0};
    esp_netif_get_ip_info(station, &ip);
    current.ipv4 = (wifi_ipv4_t){.address = ip.ip.addr, .netmask = ip.netmask.addr, .gateway = ip.gw.addr};
    if (!connecting) {
        return;
    }
    current.status = WIFI_STATUS_CONNECTED;
    current.notice = NULL;
    current.connected = target.network;
    current.connected.rssi = 0;
    sample_signal();
    connecting = false;
    automatic = true;
    retries = 0;
    remember_connection();
    ESP_LOGI(TAG, "CONNECTED rssi=%d", current.connected.rssi);
    system_clock_network(true);
}

static void finish_scan(uint16_t reason)
{
    if (!driver_initialized) {
        return;
    }
    if (!current.scanning || reason != 0) {
        esp_wifi_clear_ap_list();
        if (current.scanning) {
            current.notice = "Scan interrupted";
            current.scanning = false;
        }
        return;
    }
    static wifi_ap_record_t records[WIFI_NEARBY_LIMIT];
    uint16_t count = WIFI_NEARBY_LIMIT;
    current.scanning = false;
    current.nearby_count = 0;
    if (esp_wifi_scan_get_ap_records(&count, records) != ESP_OK) {
        esp_wifi_clear_ap_list();
        current.notice = "Scan results unavailable";
        return;
    }
    for (uint16_t index = 0; index < count; ++index) {
        wifi_network_t entry = {.rssi = records[index].rssi, .security = security_type(records[index].authmode)};
        memcpy(entry.ssid, records[index].ssid, sizeof(entry.ssid) - 1);
        bool duplicate = entry.ssid[0] == '\0';
        for (uint8_t known = 0; !duplicate && known < current.nearby_count; ++known) {
            duplicate = same_network(&entry, &current.nearby[known]);
        }
        if (!duplicate) {
            current.nearby[current.nearby_count++] = entry;
        }
    }
    current.notice = current.nearby_count == 0 ? "No networks found" : NULL;
    unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI(TAG, "SCAN_DONE count=%u ms=%lld heap=%u minimum=%u largest=%u", current.nearby_count,
             (long long)((esp_timer_get_time() - scan_started) / 1000), (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps));
}

static void forget_network(const wifi_network_t *network)
{
    int index = saved_index(network);
    if (index < 0) {
        current.notice = "Network not saved";
        return;
    }
    saved_networks_t before = saved;
    --saved.count;
    memmove(saved.entries + index, saved.entries + index + 1, (saved.count - index) * sizeof(saved.entries[0]));
    erase_secret(&saved.entries[saved.count], sizeof(saved.entries[0]));
    if (store_profiles()) {
        if (same_network(network, &target.network)) {
            automatic = false;
            retry_at = 0;
            connecting = false;
            switching = false;
            if (driver_initialized) {
                system_clock_network(false);
                esp_wifi_disconnect();
                current.status = WIFI_STATUS_IDLE;
            }
            current.connected = (wifi_network_t){0};
            erase_secret(&target, sizeof(target));
        }
        current.notice = "Network forgotten";
    } else {
        saved = before;
        current.notice = "Unable to forget network";
    }
    erase_secret(&before, sizeof(before));
}

static void handle_command(const command_t *command)
{
    static bool restore_radio;
    const wifi_network_t *network = &command->credentials.network;
    switch (command->type) {
    case ENABLE:
        if (start_radio()) {
            saved.enabled = 1;
            bool persisted = store_profiles();
            if (saved.count && current.status == WIFI_STATUS_IDLE) {
                begin_connection(&saved.entries[0], true);
            }
            if (!persisted) {
                current.notice = "Wi-Fi preference not saved";
            }
        }
        break;
    case DISABLE:
        stop_radio(false);
        saved.enabled = 0;
        current.notice = store_profiles() ? NULL : "Wi-Fi preference not saved";
        ESP_LOGI(TAG, "RADIO_OFF heap=%u", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        break;
    case SUSPEND:
        stop_radio(false);
        xSemaphoreGive(sleep_ready);
        break;
    case GAME_SUSPEND:
        restore_radio = driver_initialized;
        stop_radio(true);
        break;
    case GAME_RESUME:
        if (restore_radio && start_radio() && saved.count) {
            begin_connection(&saved.entries[0], true);
        }
        restore_radio = false;
        break;
    case SCAN:
        if (!driver_initialized || current.scanning || connecting || switching) {
            current.notice = "Enable Wi-Fi or wait";
        } else if (esp_wifi_scan_start(NULL, false) == ESP_OK) {
            current.scanning = true;
            current.nearby_count = 0;
            current.notice = NULL;
            scan_started = esp_timer_get_time();
        } else {
            current.notice = "Unable to start scan";
        }
        break;
    case CONNECT:
        begin_connection(&command->credentials, false);
        break;
    case CONNECT_SAVED: {
        int index = saved_index(network);
        if (index < 0) {
            current.notice = "Network not saved";
        } else {
            begin_connection(&saved.entries[index], true);
        }
        break;
    }
    case FORGET:
        forget_network(network);
        break;
    case RETRY:
        if (target.network.ssid[0] != '\0') {
            begin_connection(&target, automatic);
        } else if (saved.count) {
            begin_connection(&saved.entries[0], true);
        } else {
            current.notice = "Choose a network first";
        }
        break;
    case SCAN_COMPLETE:
        finish_scan(command->status);
        break;
    case DRIVER_DISCONNECT:
        disconnected(command->status);
        break;
    case DRIVER_GOT_IP:
        connected();
        break;
    }
}

static void run_service(void *context)
{
    load_profiles();
    if (saved.enabled && start_radio() && saved.count) {
        begin_connection(&saved.entries[0], true);
    }
    publish();
    int64_t sample_at = 0;
    for (;;) {
        bool timed = connecting || switching || retry_at || current.scanning;
        TickType_t wait = timed ? pdMS_TO_TICKS(100) :
                          current.status == WIFI_STATUS_CONNECTED ? pdMS_TO_TICKS(RSSI_SAMPLE_MS) : portMAX_DELAY;
        command_t command;
        if (xQueueReceive(commands, &command, wait) == pdTRUE) {
            handle_command(&command);
            bool suspended = command.type == GAME_SUSPEND;
            erase_secret(&command, sizeof(command));
            publish();
            if (suspended) xSemaphoreGive(sleep_ready);
        }
        int64_t now = esp_timer_get_time();
        if ((connecting || switching) && now >= connect_deadline) {
            if (switching) {
                launch_target();
            } else {
                connecting = false;
                esp_wifi_disconnect();
                current.status = WIFI_STATUS_IDLE;
                current.notice = "Connection or DHCP timed out";
                queue_retry();
            }
            publish();
        }
        if (current.scanning && now - scan_started > SCAN_TIMEOUT_MS * 1000LL) {
            esp_wifi_scan_stop();
            current.scanning = false;
            current.notice = "Scan timed out";
            publish();
        }
        if (retry_at && !current.scanning && now >= retry_at) {
            retry_at = 0;
            launch_target();
            publish();
        }
        if (current.status != WIFI_STATUS_CONNECTED) {
            sample_at = 0;
        } else if (now >= sample_at) {
            sample_at = now + RSSI_SAMPLE_MS * 1000LL;
            if (sample_signal()) {
                publish();
            }
        }
    }
}

esp_err_t wifi_service_start(void)
{
    commands = xQueueCreateStatic(COMMAND_QUEUE_LENGTH, sizeof(command_t), queue_storage, &queue);
    sleep_ready = xSemaphoreCreateBinaryStatic(&sleep_storage);
    if (!commands || xTaskCreate(run_service, "network", 4608, NULL, tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        commands = NULL;
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}

static esp_err_t send(command_type_t type, const wifi_network_t *network, const char *password)
{
    if (!commands) {
        return ESP_ERR_INVALID_STATE;
    }
    command_t command = {.type = type};
    if (network) {
        if (!valid_network(network)) {
            return ESP_ERR_INVALID_ARG;
        }
        command.credentials.network = *network;
    }
    if (type == CONNECT) {
        size_t length = password ? strnlen(password, WIFI_PASSWORD_LIMIT + 1) : 0;
        if (length > WIFI_PASSWORD_LIMIT) {
            return ESP_ERR_INVALID_ARG;
        }
        if (length) {
            memcpy(command.credentials.password, password, length);
        }
        if (!valid_credentials(&command.credentials)) {
            erase_secret(&command, sizeof(command));
            return ESP_ERR_INVALID_ARG;
        }
    }
    bool sent = xQueueSend(commands, &command, 0) == pdTRUE;
    erase_secret(&command, sizeof(command));
    return sent ? ESP_OK : ESP_ERR_TIMEOUT;
}

esp_err_t wifi_service_enable(bool enabled) { return send(enabled ? ENABLE : DISABLE, NULL, NULL); }
esp_err_t wifi_service_scan(void) { return send(SCAN, NULL, NULL); }
esp_err_t wifi_service_connect(const wifi_network_t *network, const char *password) { return send(CONNECT, network, password); }
esp_err_t wifi_service_connect_saved(const wifi_network_t *network) { return send(CONNECT_SAVED, network, NULL); }
esp_err_t wifi_service_forget(const wifi_network_t *network) { return send(FORGET, network, NULL); }
esp_err_t wifi_service_retry(void) { return send(RETRY, NULL, NULL); }

void wifi_service_prepare_sleep(void)
{
    if (wifi_service_status() != WIFI_STATUS_OFF && send(SUSPEND, NULL, NULL) == ESP_OK) {
        if (xSemaphoreTake(sleep_ready, pdMS_TO_TICKS(2000)) != pdTRUE) {
            ESP_LOGW(TAG, "Radio shutdown timed out before deep sleep");
        }
    }
}

#ifdef CONFIG_TINYPC_DOOM
bool wifi_service_game_suspend(void)
{
    if (send(GAME_SUSPEND, NULL, NULL) != ESP_OK) return false;
    xSemaphoreTake(sleep_ready, portMAX_DELAY);
    return true;
}

void wifi_service_game_resume(void)
{
    while (send(GAME_RESUME, NULL, NULL) == ESP_ERR_TIMEOUT) vTaskDelay(1);
}
#endif
