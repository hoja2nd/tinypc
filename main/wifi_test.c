#include <string.h>
#include "driver/uart.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "system_clock.h"
#include "wifi_service.h"
#include "web_app.h"

static const char *TAG = "wifi-test";
static const char *const prefix = "TinyPC-Test-";

void web_test_run(bool local_fixtures);
void web_test_compare_reading(void);
void web_test_after_close(void);

static bool read_line(char *buffer, size_t capacity)
{
    size_t length = 0;
    int64_t deadline = esp_timer_get_time() + 20000000;
    while (esp_timer_get_time() < deadline) {
        uint8_t byte;
        if (uart_read_bytes(UART_NUM_0, &byte, 1, pdMS_TO_TICKS(100)) != 1) {
            continue;
        }
        if (byte == '\n') {
            buffer[length] = '\0';
            return length != 0;
        }
        if (byte < 32 || byte > 126 || length + 1 >= capacity) {
            return false;
        }
        buffer[length++] = byte;
    }
    return false;
}

static bool wait_status(wifi_status_t wanted, unsigned timeout_ms)
{
    int64_t deadline = esp_timer_get_time() + timeout_ms * 1000LL;
    while (esp_timer_get_time() < deadline) {
        if (wifi_service_status() == wanted) {
            return true;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return false;
}

static void test_offline_clock(void)
{
    struct tm local;
    if (!system_clock_local(&local)) {
        return;
    }
    time_t start = time(NULL);
    vTaskDelay(pdMS_TO_TICKS(2100));
    time_t elapsed = time(NULL) - start;
    char stamp[24];
    if (system_clock_local(&local) && elapsed >= 2 && elapsed <= 3 &&
        strftime(stamp, sizeof(stamp), "%H:%M:%S %z", &local) > 0) {
        ESP_LOGI(TAG, "CLOCK_OFFLINE_PASS elapsed=%lld KST=%s", (long long)elapsed, stamp);
    } else {
        ESP_LOGE(TAG, "FAIL offline clock did not advance");
    }
}

static bool exercise(wifi_snapshot_t *snapshot, const char *ssid, char *password)
{
    if (wifi_service_enable(true) != ESP_OK || !wait_status(WIFI_STATUS_IDLE, 5000) || wifi_service_scan() != ESP_OK) {
        ESP_LOGE(TAG, "FAIL turn-on or scan start");
        return false;
    }
    wifi_network_t network = {0};
    for (unsigned retry = 0; retry < 160 && network.ssid[0] == '\0'; ++retry) {
        wifi_service_snapshot(snapshot);
        if (!snapshot->scanning) {
            for (unsigned index = 0; index < snapshot->nearby_count; ++index) {
                if (strcmp(snapshot->nearby[index].ssid, ssid) == 0) {
                    network = snapshot->nearby[index];
                    break;
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (network.ssid[0] == '\0' || network.security != WIFI_SECURITY_WPA2) {
        ESP_LOGE(TAG, "FAIL expected WPA2 fixture missing");
        return false;
    }

    char first = password[0];
    password[0] = first == 'A' ? 'B' : 'A';
    bool rejected = wifi_service_connect(&network, password) == ESP_OK &&
                    wait_status(WIFI_STATUS_CONNECTING, 5000) && wait_status(WIFI_STATUS_IDLE, 20000);
    password[0] = first;
    wifi_service_snapshot(snapshot);
    if (!rejected || snapshot->saved_count != 0 || !snapshot->notice) {
        ESP_LOGE(TAG, "FAIL bad password was not rejected cleanly");
        return false;
    }
    ESP_LOGI(TAG, "BAD_PASSWORD_PASS reason=%s", snapshot->notice);
    if (wifi_service_connect(&network, password) != ESP_OK || !wait_status(WIFI_STATUS_CONNECTED, 20000)) {
        ESP_LOGE(TAG, "FAIL valid password or DHCP");
        return false;
    }
    // Connected state is published after a successful profile save.
    wifi_service_snapshot(snapshot);
    if (snapshot->saved_count != 1 || strcmp(snapshot->saved[0].ssid, ssid) != 0) {
        ESP_LOGE(TAG, "FAIL profile was not saved");
        return false;
    }
    unsigned caps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    ESP_LOGI(TAG, "CONNECT_SAVE_PASS heap=%u minimum=%u largest=%u", (unsigned)heap_caps_get_free_size(caps),
             (unsigned)heap_caps_get_minimum_free_size(caps), (unsigned)heap_caps_get_largest_free_block(caps));
    return true;
}

static void fixture(void *context)
{
    static wifi_snapshot_t snapshot;
    char input[33] = {0};
    char password[WIFI_PASSWORD_LIMIT + 1] = {0};
    if (uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0) != ESP_OK) {
        ESP_LOGE(TAG, "FAIL test UART unavailable");
        vTaskDelete(NULL);
        return;
    }
    ESP_LOGI(TAG, "FIXTURE_READY");
    if (read_line(input, sizeof(input))) {
        wifi_service_snapshot(&snapshot);
        if (strcmp(input, "search-ui") == 0) {
            ESP_LOGI(TAG, "SEARCH_UI_UART_READY");
            while (read_line(input, sizeof(input))) {
                if (!web_app_test_queue_query(input)) {
                    break;
                }
            }
        } else if (strcmp(input, "reading") == 0) {
            if (wait_status(WIFI_STATUS_CONNECTED, 35000)) {
                web_test_compare_reading();
                web_test_run(false);
                if (web_app_test_queue_flow()) {
                    for (unsigned i = 0; i < 400 && !web_app_test_flow_done(); ++i) {
                        vTaskDelay(pdMS_TO_TICKS(100));
                    }
                    if (web_app_test_flow_done()) {
                        ESP_LOGI(TAG, "BROWSER_CLOSED wifi=%d", wifi_service_status());
                        vTaskDelay(pdMS_TO_TICKS(2000));
                        web_test_after_close();
                    }
                }
            }
            ESP_LOGI(TAG, "READING_SUITE_DONE");
        } else if (strcmp(input, "existing") == 0) {
            if (wait_status(WIFI_STATUS_CONNECTED, 20000)) {
                ESP_LOGI(TAG, "EXISTING_WIFI_PASS");
                web_test_run(false);
            } else {
                ESP_LOGW(TAG, "EXISTING_WIFI_UNAVAILABLE");
            }
        } else if (strcmp(input, "cleanup") == 0 && snapshot.saved_count == 1 &&
            strncmp(snapshot.saved[0].ssid, prefix, strlen(prefix)) == 0) {
            if (wait_status(WIFI_STATUS_CONNECTED, 20000)) {
                ESP_LOGI(TAG, "RECONNECT_AFTER_RESET_PASS");
                struct tm local;
                for (unsigned i = 0; i < 100 && !system_clock_local(&local); ++i) {
                    vTaskDelay(pdMS_TO_TICKS(100));
                }
            }
            if (wifi_service_forget(&snapshot.saved[0]) == ESP_OK) {
                for (unsigned retry = 0; retry < 60 && snapshot.saved_count != 0; ++retry) {
                    vTaskDelay(pdMS_TO_TICKS(50));
                    wifi_service_snapshot(&snapshot);
                }
            }
            if (snapshot.saved_count == 0 && wifi_service_enable(false) == ESP_OK && wait_status(WIFI_STATUS_OFF, 5000)) {
                ESP_LOGI(TAG, "FORGET_DISABLE_PASS");
                test_offline_clock();
            } else {
                ESP_LOGE(TAG, "FAIL test cleanup");
            }
        } else if (snapshot.saved_count == 0 && snapshot.status == WIFI_STATUS_OFF &&
                   strncmp(input, prefix, strlen(prefix)) == 0 && read_line(password, sizeof(password))) {
            if (exercise(&snapshot, input, password)) {
                web_test_run(true);
            } else {
                wifi_service_enable(false);
            }
        } else {
            ESP_LOGE(TAG, "FAIL fixture requires an unused Wi-Fi profile");
        }
    }
    volatile char *secret = password;
    for (size_t index = 0; index < sizeof(password); ++index) {
        secret[index] = 0;
    }
    uart_driver_delete(UART_NUM_0);
    vTaskDelete(NULL);
}

void wifi_test_start(void)
{
    if (xTaskCreate(fixture, "wifi-fixture", 8192, NULL, tskIDLE_PRIORITY + 1, NULL) != pdPASS) {
        ESP_LOGE(TAG, "FAIL fixture task unavailable");
    }
}
