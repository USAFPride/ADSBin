#include "remote_beast.h"
#include "device_security.h"
#include "wifi_station.h"
#include "remote_wireguard.h"
#include "sdkconfig.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "lwip/tcp.h"
#include "nvs.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <math.h>
#include <fcntl.h>
#include "adsbin_config.h"

/* Accessed by the HTTP and Beast sender tasks, never the RF acquisition task. */
static bool s_mlat_enabled;
static bool s_beast_configured, s_beast_enabled, s_mlat_configured;
#define MLAT_NVS_KEY "mlat_enabled"

bool remote_beast_mlat_supported(void)
{
#if defined(CONFIG_ADSBIN_MLAT_EXPERIMENTAL) && CONFIG_ADSBIN_MLAT_EXPERIMENTAL && (defined(CONFIG_ADSBIN_REMOTE_ENABLE) || defined(CONFIG_ADSBIN_WEB_HTTP_CONFIG))
    return true;
#else
    return false;
#endif
}

bool remote_beast_destination_configured(void) { return __atomic_load_n(&s_beast_configured, __ATOMIC_ACQUIRE); }
bool remote_beast_mlat_configured(void) { return __atomic_load_n(&s_mlat_configured, __ATOMIC_ACQUIRE); }

bool remote_beast_mlat_enabled(void)
{
    return remote_beast_mlat_supported() && remote_beast_mlat_configured() && __atomic_load_n(&s_mlat_enabled, __ATOMIC_ACQUIRE);
}

esp_err_t remote_beast_set_mlat_enabled(bool enabled)
{
    if (!remote_beast_mlat_supported()) return ESP_ERR_NOT_SUPPORTED;
    if (enabled && !remote_beast_mlat_configured()) return ESP_ERR_INVALID_STATE;
    nvs_handle_t n;
    esp_err_t err = nvs_open("web_cfg", NVS_READWRITE, &n);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(n, MLAT_NVS_KEY, enabled ? 1 : 0);
    if (err == ESP_OK) err = nvs_commit(n);
    nvs_close(n);
    if (err == ESP_OK) __atomic_store_n(&s_mlat_enabled, enabled, __ATOMIC_RELEASE);
    return err;
}


#if defined(CONFIG_ADSBIN_REMOTE_ENABLE) || defined(CONFIG_ADSBIN_WEB_HTTP_CONFIG)
static const char *TAG = "remote_beast";

static QueueHandle_t s_frames;
static volatile uint32_t s_dropped;
static volatile uint32_t s_sent, s_attempts, s_failures, s_reconnects, s_discarded;
static volatile uint32_t s_last_send_uptime_s;
static volatile int s_last_socket_error;
static volatile bool s_connected;
static volatile bool s_was_connected;
static bool read_destination(nvs_handle_t n, char host[48], uint16_t *port)
{
    char p[8]={0};
    size_t host_len=48, port_len=sizeof(p);
    struct in_addr addr;
    if (nvs_get_str(n,"beast_host",host,&host_len)!=ESP_OK ||
        nvs_get_str(n,"beast_port",p,&port_len)!=ESP_OK ||
        inet_pton(AF_INET,host,&addr)!=1) return false;
    char *end=NULL;
    long value=strtol(p,&end,10);
    if (!p[0] || strspn(p,"0123456789")!=strlen(p) || !end || *end || value<1 || value>65535) return false;
    uint32_t ip=ntohl(addr.s_addr);
    if (!ip || ip==UINT32_MAX || (ip>>28)>=14 || (ip>>24)==127) return false;
#ifndef CONFIG_ADSBIN_REMOTE_ENABLE
    if (!(ip>>24==10 || ip>>20==0xAC1 || ip>>16==0xC0A8)) return false;
#endif
    *port=(uint16_t)value;
    return true;
}

/* Boot and successful authenticated configuration commits only. No flash reads
 * in the per-frame encoder. Missing preference means auto-start when ready. */
void remote_beast_reload_policy(void)
{
    bool destination=false, beast_preference=false, mlat_preference=false, antenna=false;
    nvs_handle_t n;
    if (nvs_open("web_cfg",NVS_READONLY,&n)==ESP_OK) {
        char host[48]={0}, value[3]={0}; uint16_t port=0;
        destination=read_destination(n,host,&port);
        size_t len=sizeof(value);
        esp_err_t err=nvs_get_str(n,"beast_enabled",value,&len);
        beast_preference=err==ESP_ERR_NVS_NOT_FOUND || (err==ESP_OK && !strcmp(value,"1"));
        uint8_t saved=0;
        err=nvs_get_u8(n,MLAT_NVS_KEY,&saved);
        mlat_preference=err==ESP_ERR_NVS_NOT_FOUND || (err==ESP_OK && saved==1);
        float elevation=NAN; size_t size=sizeof(elevation);
        double lat=0,lon=0;
        antenna=nvs_get_blob(n,"ant_msl_m",&elevation,&size)==ESP_OK &&
            size==sizeof(elevation) && isfinite(elevation) && elevation>=-500 && elevation<=10000 &&
            config_get_ref_position(&lat,&lon) && isfinite(lat) && isfinite(lon) &&
            fabs(lat)<=90 && fabs(lon)<=180;
        nvs_close(n);
    }
    __atomic_store_n(&s_beast_configured,destination,__ATOMIC_RELEASE);
    __atomic_store_n(&s_beast_enabled,destination && beast_preference,__ATOMIC_RELEASE);
    __atomic_store_n(&s_mlat_configured,destination && antenna,__ATOMIC_RELEASE);
    __atomic_store_n(&s_mlat_enabled,remote_beast_mlat_supported() && destination && antenna && mlat_preference,__ATOMIC_RELEASE);
}

static bool bench_enabled(void)
{
    return device_security_ready() && device_security_configured() &&
        __atomic_load_n(&s_beast_enabled,__ATOMIC_ACQUIRE);
}
#ifndef CONFIG_ADSBIN_REMOTE_ENABLE
#define CONFIG_ADSBIN_REMOTE_QUEUE 256
#endif
/* Beast payload: escape every 0x1a; type '2' for 56-bit and '3' for 112-bit frames.
 * Sample-derived 12 MHz timestamps require the experimental build capability
 * and runtime preference. A disabled or invalid sample clock emits zeros.
 * They are not MLAT-qualified until RF sample continuity is field-verified.
 * RSSI magnitude is not calibrated; set zero rather than fabricate it.
 */
static size_t encode(const modes_frame_t *f, uint8_t *out, size_t cap)
{
    if (f->len_bytes != 7 && f->len_bytes != 14) return 0;
    uint8_t raw[21] = {0};
    const size_t n = 7 + f->len_bytes; // 6 timestamp bytes, 1 signal, 7/14 payload
    memcpy(raw + 7, f->data, f->len_bytes);
#if defined(CONFIG_ADSBIN_MLAT_EXPERIMENTAL) && CONFIG_ADSBIN_MLAT_EXPERIMENTAL
    if (remote_beast_mlat_enabled() && f->beast_clock_valid) {
        for (unsigned i = 0; i < 6; ++i) {
            raw[i] = (uint8_t)(f->beast_ticks >> (40u - 8u * i));
        }
    }
#endif
    size_t pos = 0;
    if (cap < 2) return 0;
    out[pos++] = 0x1a;
    out[pos++] = f->len_bytes == 7 ? '2' : '3';
    for (size_t i = 0; i < n; i++) {
        if (pos + 2 > cap) return 0;
        out[pos++] = raw[i];
        if (raw[i] == 0x1a) out[pos++] = 0x1a;
    }
    return pos;
}
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
/* Bound the connect wait so teardown can revoke the lease promptly. */
static int vpn_connect(int fd, const struct sockaddr_in *target)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) < 0) return -1;
    int rc = connect(fd, (const struct sockaddr *)target, sizeof(*target));
    if (rc < 0 && errno == EINPROGRESS) {
        fd_set writes, errors;
        FD_ZERO(&writes); FD_SET(fd, &writes);
        FD_ZERO(&errors); FD_SET(fd, &errors);
        struct timeval timeout = {.tv_sec = 2};
        rc = select(fd + 1, NULL, &writes, &errors, &timeout);
        if (rc > 0) {
            int error = 0;
            socklen_t len = sizeof(error);
            rc = getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &len);
            if (rc == 0 && error) { errno = error; rc = -1; }
        } else {
            if (rc == 0) errno = ETIMEDOUT;
            rc = -1;
        }
    }
    if (rc == 0 && fcntl(fd, F_SETFL, flags) < 0) rc = -1;
    return rc;
}
/* Do not release the interface while TCP can still reference it. SO_LINGER
 * with zero timeout is required before connect to discard queued TCP data. */
static void vpn_close(int fd)
{
    if (close(fd) != 0) {
        ESP_LOGE(TAG, "VPN socket close failed; holding route lease until reboot");
        for (;;) vTaskDelay(pdMS_TO_TICKS(5000));
    }
    remote_wireguard_release_route();
}
#endif
static void sender(void *arg)
{
    (void)arg;
    modes_frame_t frame;
    uint8_t buf[44];
    for (;;) {
        if (!wifi_station_is_connected() || !bench_enabled()) {
            s_connected = false;
            if (s_frames) {
                UBaseType_t stale = uxQueueMessagesWaiting(s_frames);
                if (stale) {
                    __atomic_fetch_add(&s_discarded, (uint32_t)stale, __ATOMIC_RELAXED);
                    xQueueReset(s_frames);
                }
            }
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
#if defined(CONFIG_ADSBIN_REMOTE_ENABLE) && !defined(CONFIG_ADSBIN_REMOTE_ALLOW_UNENCRYPTED_LAN) && !defined(CONFIG_ADSBIN_REMOTE_WIREGUARD)
        /* No transport authorized: fail closed. */
        vTaskDelay(pdMS_TO_TICKS(2000));
        continue;
#else
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
        if (!remote_wireguard_peer_up()) {
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
#endif
        char beast_host[48]={0};
        uint16_t beast_port=0;
        nvs_handle_t prefs;
        bool destination_ok=false;
        if (nvs_open("web_cfg",NVS_READONLY,&prefs)==ESP_OK) {
            destination_ok=read_destination(prefs,beast_host,&beast_port);
            nvs_close(prefs);
        }
        if (!destination_ok) { vTaskDelay(pdMS_TO_TICKS(2000)); continue; }
        struct sockaddr_in target = { .sin_family = AF_INET,
            .sin_port = htons(beast_port) };
        if (inet_pton(AF_INET, beast_host, &target.sin_addr) != 1) {
            ESP_LOGE(TAG, "Destination must be an IPv4 address");
            vTaskDelay(pdMS_TO_TICKS(5000));
            continue;
        }
#ifndef CONFIG_ADSBIN_REMOTE_ENABLE
        /* Bench forwarding is trusted private-LAN ONLY, never arbitrary public IP. */
        uint32_t addr = ntohl(target.sin_addr.s_addr);
        bool private_ip = (addr >> 24 == 10) ||
                          ((addr >> 20) == 0xAC1) ||
                          ((addr >> 16) == 0xC0A8);
        if (!private_ip) {
            ESP_LOGW(TAG, "Bench forwarding requires a private RFC1918 IPv4 destination");
            vTaskDelay(pdMS_TO_TICKS(3000));
            continue;
        }
#endif
        int fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (fd < 0) {
            s_last_socket_error = errno;
            __atomic_fetch_add(&s_failures, 1, __ATOMIC_RELAXED);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        int on = 1;
        (void)setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &on, sizeof(on));
        int idle = 30, interval = 10, count = 3;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPIDLE, &idle, sizeof(idle));
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPINTVL, &interval, sizeof(interval));
        (void)setsockopt(fd, IPPROTO_TCP, TCP_KEEPCNT, &count, sizeof(count));
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
        char ifname[16]={0}, source_ip[16]={0};
        if (!remote_wireguard_acquire_route(target.sin_addr.s_addr, ifname, source_ip)) {
            close(fd);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        struct ifreq iface = {0};
        struct linger abortive = {.l_onoff = 1, .l_linger = 0};
        struct sockaddr_in source = {.sin_family = AF_INET};
        if (strlen(ifname) >= sizeof(iface.ifr_name)) {
            vpn_close(fd);
            continue;
        }
        memcpy(iface.ifr_name, ifname, strlen(ifname)+1);
        if (setsockopt(fd, SOL_SOCKET, SO_LINGER, &abortive, sizeof(abortive)) != 0 ||
            setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, &iface, sizeof(iface)) != 0 ||
            inet_pton(AF_INET, source_ip, &source.sin_addr) != 1 ||
            bind(fd, (struct sockaddr *)&source, sizeof(source)) != 0 ||
            !remote_wireguard_peer_up()) {
            ESP_LOGW(TAG, "VPN socket binding not available; refusing Beast connection");
            vpn_close(fd);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
#endif
        struct timeval timeout = {.tv_sec = 2, .tv_usec = 0};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout));
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
        __atomic_fetch_add(&s_attempts, 1, __ATOMIC_RELAXED);
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
        if (vpn_connect(fd, &target) != 0 || !remote_wireguard_peer_up()) {
#else
        if (connect(fd, (struct sockaddr *)&target, sizeof(target)) != 0) {
#endif
            s_last_socket_error = errno;
            __atomic_fetch_add(&s_failures, 1, __ATOMIC_RELAXED);
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
            vpn_close(fd);
#else
            close(fd);
#endif
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }
        s_connected = true;
        s_last_socket_error = 0;
        if (s_was_connected) __atomic_fetch_add(&s_reconnects, 1, __ATOMIC_RELAXED);
        s_was_connected = true;
        ESP_LOGI(TAG, "Connected to Beast TCP receiver %s:%u", beast_host, (unsigned)beast_port);
        /* Drop queued frames from the disconnected period, never replay stale aircraft. */
        UBaseType_t stale = uxQueueMessagesWaiting(s_frames);
        if (stale) {
            __atomic_fetch_add(&s_discarded, (uint32_t)stale, __ATOMIC_RELAXED);
            xQueueReset(s_frames);
        }
        while (wifi_station_is_connected() && bench_enabled()
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
               && remote_wireguard_peer_up()
#endif
               ) {
            if (xQueueReceive(s_frames, &frame, pdMS_TO_TICKS(1000)) != pdTRUE) continue;
            size_t n = encode(&frame, buf, sizeof(buf));
            if (!n) continue;
            size_t offset = 0;
            while (offset < n) {
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
                if (!remote_wireguard_peer_up()) break;
#endif
                int written = send(fd, buf + offset, n - offset, 0);
                if (written <= 0) {
                    s_last_socket_error = errno;
                    break;
                }
                offset += (size_t)written;
            }
            if (offset != n) { __atomic_fetch_add(&s_failures, 1, __ATOMIC_RELAXED); break; }
            __atomic_fetch_add(&s_sent, 1, __ATOMIC_RELAXED);
            s_last_send_uptime_s = (uint32_t)(esp_timer_get_time() / 1000000ULL);
        }
        s_connected = false;
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
        vpn_close(fd);
#else
        close(fd);
#endif
        vTaskDelay(pdMS_TO_TICKS(500));
#endif
    }
}
esp_err_t remote_beast_start(void)
{
    if (s_frames) return ESP_OK;
    remote_beast_reload_policy();
    s_frames = xQueueCreate(CONFIG_ADSBIN_REMOTE_QUEUE, sizeof(modes_frame_t));
    if (!s_frames) return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCore(sender, "beast_tcp", 4096, NULL, 4, NULL, 1) != pdPASS)
        return ESP_ERR_NO_MEM;
    return ESP_OK;
}
void remote_beast_offer(const modes_frame_t *f)
{
    if (!f || !s_frames) return;
    /* Never build a backlog while the link is offline or forwarding disabled.
     * The decode task must remain non-blocking regardless of network state. */
    if (!wifi_station_is_connected() || !s_connected) {
        __atomic_fetch_add(&s_discarded, 1, __ATOMIC_RELAXED);
        return;
    }
    if (xQueueSend(s_frames, f, 0) != pdTRUE) __atomic_fetch_add(&s_dropped, 1, __ATOMIC_RELAXED);
}
#else
void remote_beast_reload_policy(void) { }
esp_err_t remote_beast_start(void) { return ESP_ERR_NOT_SUPPORTED; }
void remote_beast_offer(const modes_frame_t *f) { (void)f; }
#endif

void remote_beast_get_stats(remote_beast_stats_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
#if defined(CONFIG_ADSBIN_REMOTE_ENABLE) || defined(CONFIG_ADSBIN_WEB_HTTP_CONFIG)
    out->enabled = bench_enabled();
    out->connected = s_connected;
    out->sent = __atomic_load_n(&s_sent, __ATOMIC_RELAXED);
    out->dropped = __atomic_load_n(&s_dropped, __ATOMIC_RELAXED);
    out->connect_attempts = __atomic_load_n(&s_attempts, __ATOMIC_RELAXED);
    out->failures = __atomic_load_n(&s_failures, __ATOMIC_RELAXED);
    out->reconnects = __atomic_load_n(&s_reconnects, __ATOMIC_RELAXED);
    out->discarded_offline = __atomic_load_n(&s_discarded, __ATOMIC_RELAXED);
    out->last_send_uptime_s = s_last_send_uptime_s;
    out->last_socket_error = s_last_socket_error;
    out->queued = s_frames ? (uint32_t)uxQueueMessagesWaiting(s_frames) : 0;
#endif
}

