#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

enum { WIFI_NEARBY_LIMIT = 12, WIFI_SAVED_LIMIT = 6, WIFI_PASSWORD_LIMIT = 64 };

typedef enum {
    WIFI_SECURITY_OPEN,
    WIFI_SECURITY_WPA,
    WIFI_SECURITY_WPA2,
    WIFI_SECURITY_WPA3,
    WIFI_SECURITY_UNSUPPORTED,
} wifi_security_t;

typedef enum {
    WIFI_STATUS_OFF,
    WIFI_STATUS_IDLE,
    WIFI_STATUS_CONNECTING,
    WIFI_STATUS_CONNECTED,
} wifi_status_t;

typedef struct {
    char ssid[33];
    uint8_t security;
    int8_t rssi;
} wifi_network_t;

typedef struct {
    uint32_t address;
    uint32_t netmask;
    uint32_t gateway;
} wifi_ipv4_t;

typedef struct {
    wifi_status_t status;
    bool scanning;
    uint8_t nearby_count;
    uint8_t saved_count;
    wifi_network_t nearby[WIFI_NEARBY_LIMIT];
    wifi_network_t saved[WIFI_SAVED_LIMIT];
    wifi_network_t connected;
    wifi_ipv4_t ipv4;
    const char *notice;
} wifi_snapshot_t;

esp_err_t wifi_service_start(void);
void wifi_service_snapshot(wifi_snapshot_t *snapshot);
wifi_status_t wifi_service_status(void);
wifi_status_t wifi_service_link_status(int8_t *rssi);
bool wifi_service_local_ipv4(wifi_ipv4_t *ipv4);
const char *wifi_service_status_label(wifi_status_t status);
const char *wifi_service_security_label(uint8_t security);
esp_err_t wifi_service_enable(bool enabled);
esp_err_t wifi_service_scan(void);
esp_err_t wifi_service_connect(const wifi_network_t *network, const char *password);
esp_err_t wifi_service_connect_saved(const wifi_network_t *network);
esp_err_t wifi_service_forget(const wifi_network_t *network);
esp_err_t wifi_service_retry(void);
void wifi_service_prepare_sleep(void);
#ifdef CONFIG_TINYPC_DOOM
bool wifi_service_game_suspend(void);
void wifi_service_game_resume(void);
#endif
