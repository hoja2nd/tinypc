#include "system_clock.h"

#include <stdlib.h>
#include "button_events.h"
#include "esp_log.h"
#include "esp_netif_sntp.h"

static const char *TAG = "system-clock";
static bool sntp_running;

void system_clock_init(void)
{
    if (setenv("TZ", "KST-9", 1) == 0) {
        tzset();
    }
}

static void synced(struct timeval *time)
{
    ESP_LOGI(TAG, "SYNC_OK epoch=%lld", (long long)time->tv_sec);
    button_events_notify_network();
}

void system_clock_network(bool connected)
{
    // The Wi-Fi worker is the only caller. Stopping SNTP leaves the system clock running.
    if (!connected && sntp_running) {
        esp_netif_sntp_deinit();
        sntp_running = false;
    } else if (connected && !sntp_running) {
        esp_sntp_config_t config = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_TINYPC_NTP_SERVER);
        config.wait_for_sync = false;
        config.sync_cb = synced;
        esp_err_t result = esp_netif_sntp_init(&config);
        sntp_running = result == ESP_OK;
        if (!sntp_running) {
            ESP_LOGW(TAG, "SNTP unavailable: %s", esp_err_to_name(result));
        }
    }
}

bool system_clock_local(struct tm *local)
{
    const time_t first_valid = 1577836800; // 2020-01-01 UTC. Excludes the unset RTC epoch.
    time_t now = time(NULL);
    return now >= first_valid && localtime_r(&now, local) != NULL;
}
