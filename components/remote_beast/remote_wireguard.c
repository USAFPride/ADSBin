/* Experimental handshake-only stage for ESPHome WireGuard v0.4.8.
 * All library calls belong to the monitor task and run on the lwIP core
 * using tcpip_callback and a
 * task notification to serialize with lwIP's own timers and DNS callbacks.
 * Beast stays fail-closed until interface-bound routing is implemented.
 */
#include "remote_wireguard.h"
#include "wifi_station.h"
#include "sdkconfig.h"
#include "esp_log.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
#include <time.h>
#include <string.h>
#include "esp_netif_sntp.h"
#include "esp_wireguard.h"
#include "wireguard_settings.h"
#include "lwip/tcpip.h"

static const char *TAG = "remote_wg";
static wireguard_ctx_t s_ctx = ESP_WIREGUARD_CONTEXT_DEFAULT();
static wireguard_config_t s_cfg = ESP_WIREGUARD_CONFIG_DEFAULT();
static wireguard_settings_t s_settings;
static TaskHandle_t s_task;
static bool s_ntp_started;

/* One outstanding call, owned by the monitor task. No cross-task access
 * to the library context. The callback never waits on the monitor. */
typedef enum { WG_INIT, WG_CONNECT, WG_PEER, WG_DISCONNECT } wg_op_t;
typedef struct {
    wg_op_t op;
    TaskHandle_t waiter;
    esp_err_t result;
} wg_call_t;
static void wg_on_tcpip(void *arg)
{
    wg_call_t *call = arg;
    switch (call->op) {
    case WG_INIT:
        call->result = esp_wireguard_init(&s_cfg, &s_ctx);
        break;
    case WG_CONNECT:
        call->result = esp_wireguard_connect(&s_ctx);
        break;
    case WG_PEER:
        call->result = s_ctx.netif ? esp_wireguard_peer_is_up(&s_ctx) : ESP_ERR_INVALID_STATE;
        break;
    case WG_DISCONNECT:
        /* Upstream restores the saved default unconditionally. We never set
         * a VPN default; retain the current physical default instead. */
        if (s_ctx.netif) {
            s_ctx.netif_default = netif_default;
            call->result = esp_wireguard_disconnect(&s_ctx);
        } else call->result = ESP_OK;
        break;
    }
    xTaskNotifyGive(call->waiter);
}
static esp_err_t wg_call(wg_op_t op)
{
    wg_call_t call = { .op = op, .waiter = xTaskGetCurrentTaskHandle(), .result = ESP_FAIL };
    if (tcpip_callback(wg_on_tcpip, &call) != ERR_OK) return ESP_FAIL;
    /* Stack argument must remain live until callback completes. This wait
     * is on Core 1 only; no USB, decoder or Beast queue waits on it. */
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    return call.result;
}

static void wg_monitor_task(void *arg)
{
    (void)arg;
    bool initialized = false;
    for (;;) {
        if (!wifi_station_is_connected()) {
            vTaskDelay(pdMS_TO_TICKS(1500));
            continue;
        }
        if (!s_ntp_started) {
            esp_sntp_config_t ntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            if (esp_netif_sntp_init(&ntp) == ESP_OK) s_ntp_started = true;
        }
        if (time(NULL) < 1700000000) {
            vTaskDelay(pdMS_TO_TICKS(1500));
            continue;
        }
        if (!initialized) {
            esp_err_t err = wg_call(WG_INIT);
            if (err != ESP_OK) {
                ESP_LOGW(TAG, "WireGuard init: %s", esp_err_to_name(err));
                vTaskDelay(pdMS_TO_TICKS(5000));
                continue;
            }
            initialized = true;
        }
        /* v0.4.8 supports disconnect/connect on the same context.
         * Keep config storage stable for asynchronous DNS callbacks. */
        esp_err_t err = ESP_ERR_RETRY;
        for (int attempt = 0; attempt < 20 && wifi_station_is_connected(); ++attempt) {
            err = wg_call(WG_CONNECT);
            if (err != ESP_ERR_RETRY) break;
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        if (err == ESP_OK) {
            bool announced = false;
            for (int elapsed = 0; wifi_station_is_connected();) {
                bool peer = wg_call(WG_PEER) == ESP_OK;
                if (peer) {
                    if (!announced) ESP_LOGI(TAG, "WireGuard handshake established (Beast blocked: routing pending)");
                    announced = true;
                } else if (announced || ++elapsed >= 20) {
                    ESP_LOGW(TAG, "WireGuard peer unavailable");
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        } else ESP_LOGW(TAG, "WireGuard connect: %s", esp_err_to_name(err));
        /* Do not reconnect until cleanup has executed on the TCP/IP thread. */
        while (wg_call(WG_DISCONNECT) != ESP_OK) vTaskDelay(pdMS_TO_TICKS(1000));
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

esp_err_t remote_wireguard_start(void)
{
    if (s_task) return ESP_ERR_INVALID_STATE;
    esp_err_t err = wireguard_settings_load(&s_settings);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Saved WireGuard settings unavailable: %s", esp_err_to_name(err));
        return err;
    }
    s_cfg.private_key = s_settings.private_key;
    s_cfg.public_key = s_settings.public_key;
    s_cfg.preshared_key = s_settings.preshared_key[0] ? s_settings.preshared_key : NULL;
    s_cfg.address = s_settings.local_ip;
    s_cfg.netmask = "255.255.255.255";
    s_cfg.endpoint = s_settings.endpoint;
    s_cfg.port = s_settings.port;
    s_cfg.persistent_keepalive = 25;
    if (xTaskCreatePinnedToCore(wg_monitor_task, "remote_wg", 8192, NULL, 4,
                               &s_task, 1) != pdPASS) {
        wireguard_settings_clear(&s_settings);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
/* A handshake is not authorization to transmit. No routing implemented yet. */
bool remote_wireguard_peer_up(void) { return false; }
#else
esp_err_t remote_wireguard_start(void) { return ESP_ERR_NOT_SUPPORTED; }
bool remote_wireguard_peer_up(void) { return false; }
#endif
