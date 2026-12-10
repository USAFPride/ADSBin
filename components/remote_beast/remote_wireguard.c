/* Experimental interface-bound Beast transport for ESPHome WireGuard v0.4.8.
 * All library calls belong to the monitor task and run on the lwIP core
 * using tcpip_callback and a
 * task notification to serialize with lwIP's own timers and DNS callbacks.
 * Keep the physical default route; lease the VPN interface until TCP closes.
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
#include "lwip/netdb.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"
#include "lwip/pbuf.h"
#include "lwip/prot/ip4.h"
#include "lwip_default_hooks.h"
#include "nvs.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "lwip/opt.h"
#if !LWIP_ESP_NETIF_DATA
#error "WireGuard requires separate ESP-NETIF client data (ESP_NETIF_BRIDGE_EN)"
#endif
/* Retained across panic/software resets, not guaranteed across power loss. */
#define WG_BOOT_MARK 0x57474331u
RTC_NOINIT_ATTR static uint32_t s_wg_boot_mark;

#include <stdio.h>

static const char *TAG = "remote_wg";
static wireguard_ctx_t s_ctx = ESP_WIREGUARD_CONTEXT_DEFAULT();
static wireguard_config_t s_cfg = ESP_WIREGUARD_CONFIG_DEFAULT();
static wireguard_settings_t s_settings;
static TaskHandle_t s_task;
static bool s_ntp_started;
/* Keep a numeric endpoint for the library: resolve the saved DDNS name on
 * the monitor task before every new session, never on the TCP/IP thread. */
static char s_resolved_endpoint[16];
#define WG_RETRY_MIN_MS 5000u
#define WG_RETRY_MAX_MS 60000u
#define WG_HANDSHAKE_MAX_AGE_S 180

static esp_err_t resolve_endpoint(void)
{
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_DGRAM};
    struct addrinfo *result = NULL;
    int rc = getaddrinfo(s_settings.endpoint, NULL, &hints, &result);
    if (rc != 0 || !result) {
        if (result) freeaddrinfo(result);
        return ESP_FAIL;
    }
    bool valid = false;
    for (struct addrinfo *it = result; it; it = it->ai_next) {
        if (it->ai_family != AF_INET || it->ai_addrlen < sizeof(struct sockaddr_in)) continue;
        const struct sockaddr_in *a = (const struct sockaddr_in *)it->ai_addr;
        uint32_t ip = ntohl(a->sin_addr.s_addr);
        if (!ip || (ip >> 24) == 127 || (ip >> 28) >= 14) continue;
        if (inet_ntop(AF_INET, &a->sin_addr, s_resolved_endpoint, sizeof(s_resolved_endpoint))) {
            valid = true;
            break;
        }
    }
    freeaddrinfo(result);
    return valid ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static void retry_delay(uint32_t *delay_ms)
{
    vTaskDelay(pdMS_TO_TICKS(*delay_ms));
    *delay_ms = *delay_ms >= WG_RETRY_MAX_MS / 2 ? WG_RETRY_MAX_MS : *delay_ms * 2;
}
static char s_destination[16];
static uint32_t s_destination_ip;
static char s_management[16];
static uint32_t s_management_ip, s_tunnel_ip;
/* These fields and the IP hooks are owned exclusively by the TCP/IP core. */
static uint32_t s_guard_ip;
static struct netif *s_guard_netif;
static bool s_guard_ready;

/* Returning NULL from a route hook means fallback, not denial. This
 * private, unregistered sink has no linkoutput or network side effects. */
static err_t drop_output(struct netif *n, struct pbuf *p, const ip4_addr_t *dst)
{ (void)n; (void)p; (void)dst; return ERR_RTE; }
static struct netif s_drop_netif = { .output = drop_output, .name = {'d','r'} };

struct netif *adsbin_ip4_route_src(const ip4_addr_t *src, const ip4_addr_t *dest)
{
    if (src && s_guard_ip && ip4_addr_get_u32(src) == s_guard_ip) {
        if (dest && s_guard_ready && s_guard_netif && netif_is_up(s_guard_netif) &&
            netif_is_link_up(s_guard_netif) &&
            (ip4_addr_get_u32(dest) == s_destination_ip ||
             (s_management_ip && ip4_addr_get_u32(dest) == s_management_ip)))
            return s_guard_netif;
        return &s_drop_netif;
    }
    return ip4_route_src_hook(src, dest);
}

/* The v0.4.8 decrypt path calls ip_input directly and its own AllowedIPs
 * check uses the inner destination, not the inner source. Enforce both
 * the ingress interface and source here, before TCP handles even a SYN. */
int adsbin_ip4_input(struct pbuf *p, struct netif *inp)
{
    if (!s_guard_ip) return 0;
    struct ip_hdr ip;
    if (pbuf_copy_partial(p, &ip, sizeof(ip), 0) != sizeof(ip)) return 0;
    uint32_t src = ip.src.addr, dst = ip.dest.addr;
    bool vpn = s_guard_netif && inp == s_guard_netif;
    bool permitted = s_guard_ready && dst == s_guard_ip &&
        (src == s_destination_ip || (s_management_ip && src == s_management_ip));
    if ((vpn && !permitted) || (!vpn && dst == s_guard_ip)) {
        pbuf_free(p);
        return 1;
    }
    return 0;
}
static portMUX_TYPE s_route_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_ready, s_leased;
static remote_wireguard_status_t s_status = {.supported=true, .state="disabled",
#ifdef CONFIG_ADSBIN_WG_REMOTE_WEB
    .remote_web_supported=true,
#endif
};
static void status_state(const char *state, esp_err_t error)
{
    taskENTER_CRITICAL(&s_route_lock);
    s_status.state = state;
    s_status.last_error = error;
    taskEXIT_CRITICAL(&s_route_lock);
}
void remote_wireguard_get_status(remote_wireguard_status_t *out)
{
    if (!out) return;
    taskENTER_CRITICAL(&s_route_lock);
    *out = s_status;
    out->connected = s_ready;
    taskEXIT_CRITICAL(&s_route_lock);
    out->connected = out->connected && wifi_station_is_connected();
}
/* Missing preference defaults OFF; read errors refuse activation. */
static esp_err_t load_enabled(bool *enabled)
{
    *enabled = false;
    nvs_handle_t n;
    esp_err_t err = nvs_open("web_cfg", NVS_READONLY, &n);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    char value[2] = {0}; size_t len = sizeof(value);
    err = nvs_get_str(n, "wg_enabled", value, &len);
    nvs_close(n);
    if (err == ESP_ERR_NVS_NOT_FOUND) return ESP_OK;
    if (err != ESP_OK) return err;
    if (strcmp(value,"0") && strcmp(value,"1")) return ESP_ERR_INVALID_ARG;
    *enabled = !strcmp(value,"1");
    return ESP_OK;
}
static char s_interface[16];

bool remote_wireguard_management_allowed(uint32_t peer, uint32_t local)
{
#ifdef CONFIG_ADSBIN_WG_REMOTE_WEB
    taskENTER_CRITICAL(&s_route_lock);
    bool allowed = s_ready && s_management_ip && peer == s_management_ip && local == s_tunnel_ip;
    taskEXIT_CRITICAL(&s_route_lock);
    return allowed && wifi_station_is_connected();
#else
    (void)peer; (void)local; return false;
#endif
}

/* Protect only bounded copies of route metadata, never network calls. */
bool remote_wireguard_peer_up(void)
{
    taskENTER_CRITICAL(&s_route_lock);
    bool ready = s_ready;
    taskEXIT_CRITICAL(&s_route_lock);
    return ready && wifi_station_is_connected();
}
bool remote_wireguard_acquire_route(uint32_t destination, char name[16], char source[16])
{
    if (!name || !source || !wifi_station_is_connected()) return false;
    taskENTER_CRITICAL(&s_route_lock);
    bool ok = s_ready && !s_leased && destination == s_destination_ip;
    if (ok) {
        s_leased = true;
        memcpy(name, s_interface, 16);
        memcpy(source, s_settings.local_ip, 16);
    }
    taskEXIT_CRITICAL(&s_route_lock);
    return ok;
}
void remote_wireguard_release_route(void)
{
    taskENTER_CRITICAL(&s_route_lock);
    s_leased = false;
    taskEXIT_CRITICAL(&s_route_lock);
}
static void revoke_route(void)
{
    taskENTER_CRITICAL(&s_route_lock);
    s_ready = false;
    taskEXIT_CRITICAL(&s_route_lock);
    /* The sender owns the only lease and must abort-close its socket before
     * the netif can be removed/reused. A stuck sender blocks reconnection,
     * never allows a fallback to another interface. */
    for (;;) {
        taskENTER_CRITICAL(&s_route_lock);
        bool leased = s_leased;
        taskEXIT_CRITICAL(&s_route_lock);
        if (!leased) break;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}
static esp_err_t load_destination(void)
{
    nvs_handle_t n;
    esp_err_t err = nvs_open("web_cfg", NVS_READONLY, &n);
    if (err != ESP_OK) return err;
    size_t len = sizeof(s_destination);
    err = nvs_get_str(n, "beast_host", s_destination, &len);
    if (err == ESP_OK) {
        size_t mgmt_len = sizeof(s_management);
        esp_err_t m = nvs_get_str(n, "wg_mgmt_ip", s_management, &mgmt_len);
        if (m != ESP_OK && m != ESP_ERR_NVS_NOT_FOUND) err = m;
    }
    nvs_close(n);
    struct in_addr addr;
    if (err != ESP_OK) return err;
    if (inet_pton(AF_INET, s_destination, &addr) != 1) return ESP_ERR_INVALID_ARG;
    uint32_t ip = ntohl(addr.s_addr);
    if (!ip || (ip >> 24) == 127 || (ip >> 28) >= 14) return ESP_ERR_INVALID_ARG;
    s_destination_ip = addr.s_addr;
    if (inet_pton(AF_INET, s_settings.local_ip, &addr) != 1) return ESP_ERR_INVALID_ARG;
    s_tunnel_ip = addr.s_addr;
    if (s_tunnel_ip == s_destination_ip) return ESP_ERR_INVALID_ARG;
#ifdef CONFIG_ADSBIN_WG_REMOTE_WEB
    if (s_management[0]) {
        if (inet_pton(AF_INET, s_management, &addr) != 1) return ESP_ERR_INVALID_ARG;
        uint32_t host = ntohl(addr.s_addr);
        if (!((host >> 24) == 10 || (host >> 20) == 0xac1 || (host >> 16) == 0xc0a8) ||
            addr.s_addr == s_tunnel_ip) return ESP_ERR_INVALID_ARG;
        s_management_ip = addr.s_addr;
    }
#endif
    return ESP_OK;
}

/* One outstanding call, owned by the monitor task. No cross-task access
 * to the library context. The callback never waits on the monitor. */
typedef enum { WG_INIT, WG_CONNECT, WG_PEER, WG_REVOKE, WG_DISCONNECT } wg_op_t;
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
        ESP_LOGI(TAG, "Initializing WireGuard on TCP/IP core");
        call->result = esp_wireguard_init(&s_cfg, &s_ctx);
        break;
    case WG_CONNECT:
        /* Never claim a tunnel address already assigned to a physical netif. */
        for (struct netif *n = netif_list; n; n = n->next) {
            if (n != s_ctx.netif && ip4_addr_get_u32(netif_ip4_addr(n)) == s_tunnel_ip) {
                call->result = ESP_ERR_INVALID_STATE;
                goto complete;
            }
        }
        s_guard_ip = s_tunnel_ip;
        ESP_LOGI(TAG, "Creating WireGuard interface (separate ESP-NETIF client data)");
        call->result = esp_wireguard_connect(&s_ctx);
        s_guard_netif = s_ctx.netif;
        if (call->result == ESP_OK) {
            call->result = esp_wireguard_add_allowed_ip(&s_ctx, s_destination, "255.255.255.255");
            ESP_LOGI(TAG, "Beast allowed-IP install: %s", esp_err_to_name(call->result));
            if (call->result == ESP_OK && s_management_ip && s_management_ip != s_destination_ip) {
                call->result = esp_wireguard_add_allowed_ip(&s_ctx, s_management, "255.255.255.255");
                ESP_LOGI(TAG, "Management allowed-IP install: %s", esp_err_to_name(call->result));
            }
            if (call->result == ESP_OK && s_ctx.netif) {
                snprintf(s_interface, sizeof(s_interface), "%c%c%u",
                         s_ctx.netif->name[0], s_ctx.netif->name[1], (unsigned)s_ctx.netif->num);
                if (s_ctx.netif->name[0] != 'w' || s_ctx.netif->name[1] != 'g')
                    call->result = ESP_ERR_INVALID_STATE;
            } else if (call->result == ESP_OK) call->result = ESP_ERR_INVALID_STATE;
        }
        break;
    case WG_PEER: {
        call->result = s_ctx.netif ? esp_wireguard_peer_is_up(&s_ctx) : ESP_ERR_INVALID_STATE;
        time_t handshake = 0;
        if (call->result == ESP_OK) {
            call->result = esp_wireguard_latest_handshake(&s_ctx, &handshake);
            time_t now = time(NULL);
            if (call->result == ESP_OK && (handshake > now + 5 || now - handshake > WG_HANDSHAKE_MAX_AGE_S))
                call->result = ESP_ERR_TIMEOUT;
        }
        s_guard_ready = call->result == ESP_OK;
        if (handshake > 0) {
            taskENTER_CRITICAL(&s_route_lock);
            s_status.last_handshake = (int64_t)handshake;
            taskEXIT_CRITICAL(&s_route_lock);
        }
        break;
    }
    case WG_REVOKE:
        s_guard_ready = false;
        call->result = ESP_OK;
        break;
    case WG_DISCONNECT:
        s_guard_ready = false;
        /* Upstream restores the saved default unconditionally. We never set
         * a VPN default; retain the current physical default instead. */
        if (s_ctx.netif) {
            s_ctx.netif_default = netif_default;
            call->result = esp_wireguard_disconnect(&s_ctx);
        } else call->result = ESP_OK;
        s_guard_netif = NULL;
        break;
    }
complete:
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
    bool initialized = false, was_connected = false;
    uint32_t retry_ms = WG_RETRY_MIN_MS;
    for (;;) {
        if (!wifi_station_is_connected()) {
            status_state("waiting_wifi", ESP_OK);
            vTaskDelay(pdMS_TO_TICKS(1500));
            continue;
        }
        if (!s_ntp_started) {
            esp_sntp_config_t ntp = ESP_NETIF_SNTP_DEFAULT_CONFIG("pool.ntp.org");
            if (esp_netif_sntp_init(&ntp) == ESP_OK) s_ntp_started = true;
        }
        if (time(NULL) < 1700000000) {
            status_state("waiting_time", ESP_OK);
            vTaskDelay(pdMS_TO_TICKS(1500));
            continue;
        }
        /* getaddrinfo honors the lwIP resolver cache and DNS TTL. Never
         * overwrite a live library endpoint; cleanup completed last cycle. */
        status_state("resolving", ESP_OK);
        esp_err_t dns_err = resolve_endpoint();
        if (dns_err != ESP_OK) {
            status_state("dns_error", dns_err);
            ESP_LOGW(TAG, "WireGuard endpoint resolution failed; retrying");
            retry_delay(&retry_ms);
            continue;
        }
        if (!wifi_station_is_connected()) continue;
        taskENTER_CRITICAL(&s_route_lock);
        memcpy(s_status.endpoint_ip,s_resolved_endpoint,sizeof(s_status.endpoint_ip));
        s_status.attempts++;
        taskEXIT_CRITICAL(&s_route_lock);
        status_state("connecting", ESP_OK);
        ESP_LOGI(TAG, "WireGuard endpoint resolved to %s", s_resolved_endpoint);
        if (!initialized) {
            esp_err_t err = wg_call(WG_INIT);
            if (err != ESP_OK) {
                status_state("init_error", err);
                ESP_LOGW(TAG, "WireGuard init: %s", esp_err_to_name(err));
                retry_delay(&retry_ms);
                continue;
            }
            initialized = true;
        }
        /* v0.4.8 supports disconnect/connect on the same context. Its
         * internal DNS calls now receive a numeric address, avoiding a
         * late hostname callback overwriting a later session endpoint. */
        esp_err_t err = ESP_ERR_RETRY;
        for (int attempt = 0; attempt < 20 && wifi_station_is_connected(); ++attempt) {
            err = wg_call(WG_CONNECT);
            if (err != ESP_ERR_RETRY) break;
            vTaskDelay(pdMS_TO_TICKS(500));
        }
        if (err == ESP_OK) {
            bool announced = false;
            for (int elapsed = 0; wifi_station_is_connected();) {
                esp_err_t peer_err = wg_call(WG_PEER);
                bool peer = peer_err == ESP_OK;
                if (peer) {
                    if (!announced) {
                        taskENTER_CRITICAL(&s_route_lock);
                        s_ready = true;
                        s_status.state = "connected";
                        s_status.last_error = ESP_OK;
                        if (was_connected) s_status.reconnects++;
                        was_connected = true;
                        taskEXIT_CRITICAL(&s_route_lock);
                        retry_ms = WG_RETRY_MIN_MS;
                        ESP_LOGI(TAG, "WireGuard handshake established; Beast route available");
                    }
                    announced = true;
                } else if (announced || ++elapsed >= 20) {
                    status_state("handshake_error", peer_err);
                    ESP_LOGW(TAG, "WireGuard peer unavailable");
                    break;
                }
                vTaskDelay(pdMS_TO_TICKS(1000));
            }
        } else {
            status_state("connect_error", err);
            ESP_LOGW(TAG, "WireGuard connect: %s", esp_err_to_name(err));
        }
        if (!wifi_station_is_connected()) status_state("waiting_wifi", ESP_OK);
        while (wg_call(WG_REVOKE) != ESP_OK) vTaskDelay(pdMS_TO_TICKS(100));
        revoke_route();
        /* Do not reconnect until cleanup has executed on the TCP/IP thread. */
        while (wg_call(WG_DISCONNECT) != ESP_OK) vTaskDelay(pdMS_TO_TICKS(1000));
        retry_delay(&retry_ms);
    }
}

esp_err_t remote_wireguard_start(void)
{
    if (s_task) return ESP_ERR_INVALID_STATE;
    bool enabled = false;
    esp_err_t err = load_enabled(&enabled);
    if (err != ESP_OK) { status_state("configuration_error", err); return err; }
    taskENTER_CRITICAL(&s_route_lock);
    s_status.enabled = enabled;
    taskEXIT_CRITICAL(&s_route_lock);
    if (!enabled) { s_wg_boot_mark=0; return ESP_OK; }
    /* A panic/reset while VPN was active must leave local recovery available.
     * Conservatively suppress VPN after an abnormal warm reset, even if the
     * fault was unrelated. Power-on and intentional software reboot retry. */
    esp_reset_reason_t reason=esp_reset_reason();
    if (s_wg_boot_mark==WG_BOOT_MARK && reason!=ESP_RST_POWERON && reason!=ESP_RST_SW) {
        status_state("recovery_hold", ESP_ERR_INVALID_STATE);
        ESP_LOGW(TAG, "VPN recovery hold after reset reason %d; save disabled then reboot before retry", (int)reason);
        return ESP_OK;
    }
    s_wg_boot_mark=WG_BOOT_MARK;
    err = wireguard_settings_load(&s_settings);
    if (err != ESP_OK) {
        status_state("configuration_error", err);
        ESP_LOGW(TAG, "Saved WireGuard settings unavailable: %s", esp_err_to_name(err));
        return err;
    }
    err = load_destination();
    if (err != ESP_OK) {
        wireguard_settings_clear(&s_settings);
        status_state("configuration_error", err);
        ESP_LOGW(TAG, "Saved Beast destination required for VPN routing");
        return err;
    }
    taskENTER_CRITICAL(&s_route_lock);
    s_status.configured = true;
    memcpy(s_status.tunnel_ip, s_settings.local_ip, sizeof(s_status.tunnel_ip));
    taskEXIT_CRITICAL(&s_route_lock);
    ESP_LOGI(TAG, "Saved VPN configuration validated; starting monitor");
    status_state("waiting_wifi", ESP_OK);
    s_cfg.private_key = s_settings.private_key;
    s_cfg.public_key = s_settings.public_key;
    s_cfg.preshared_key = s_settings.preshared_key[0] ? s_settings.preshared_key : NULL;
    s_cfg.address = s_settings.local_ip;
    s_cfg.netmask = "255.255.255.255";
    s_cfg.endpoint = s_resolved_endpoint;
    s_cfg.port = s_settings.port;
    s_cfg.persistent_keepalive = 25;
    if (xTaskCreatePinnedToCore(wg_monitor_task, "remote_wg", 8192, NULL, 4,
                               &s_task, 1) != pdPASS) {
        wireguard_settings_clear(&s_settings);
        status_state("init_error", ESP_ERR_NO_MEM);
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
#else
void remote_wireguard_get_status(remote_wireguard_status_t *out)
{
    if (out) *out = (remote_wireguard_status_t){.state="unsupported"};
}
esp_err_t remote_wireguard_start(void) { return ESP_ERR_NOT_SUPPORTED; }
bool remote_wireguard_peer_up(void) { return false; }
bool remote_wireguard_acquire_route(uint32_t destination, char name[16], char source[16])
{ (void)destination; (void)name; (void)source; return false; }
void remote_wireguard_release_route(void) { }
bool remote_wireguard_management_allowed(uint32_t peer, uint32_t local)
{ (void)peer; (void)local; return false; }
#endif
