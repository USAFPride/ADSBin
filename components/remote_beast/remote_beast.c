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
#define BEAST_BATCH_FRAMES 16u
#define BEAST_FRAME_MAX 44u
#define BEAST_WRITE_DEADLINE_US 2000000LL
static uint32_t interval_capture_age,interval_sender_gap;
static uint32_t s_queue_peak,s_write_peak_us,s_queue_age_peak_us,s_sender_gap_peak_us;
static uint32_t s_write_calls,s_backpressure,s_partial_writes,s_failed_frames,s_batches,s_inflight;
static void beast_peak(uint32_t *p,uint32_t v)
{
    uint32_t old=__atomic_load_n(p,__ATOMIC_RELAXED);
    while(v>old && !__atomic_compare_exchange_n(p,&old,v,true,__ATOMIC_RELAXED,__ATOMIC_RELAXED)){}
}
static uint32_t beast_elapsed(int64_t start)
{
    int64_t d=esp_timer_get_time()-start;
    return d<=0?0u:d>UINT32_MAX?UINT32_MAX:(uint32_t)d;
}
/* Only sender drains. Avoid reset/count races with the producer. */
static void discard_pending(void)
{
    modes_frame_t stale;
    while(xQueueReceive(s_frames,&stale,0)==pdTRUE)
        __atomic_fetch_add(&s_discarded,1,__ATOMIC_RELAXED);
}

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
    uint8_t buf[BEAST_BATCH_FRAMES*BEAST_FRAME_MAX];
    size_t ends[BEAST_BATCH_FRAMES];
    for (;;) {
        if (!wifi_station_is_connected() || !bench_enabled()) {
            __atomic_store_n(&s_connected,false,__ATOMIC_RELEASE);
            if(s_frames)discard_pending();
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
        /* Connected socket writes must not wait indefinitely inside lwIP. */
        int flags=fcntl(fd,F_GETFL,0);
        if(flags<0 || fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0){
            s_last_socket_error=errno;
            __atomic_fetch_add(&s_failures,1,__ATOMIC_RELAXED);
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
            vpn_close(fd);
#else
            close(fd);
#endif
            vTaskDelay(pdMS_TO_TICKS(500));
            continue;
        }
        /* No replay across connections. Publish connected only after drain. */
        discard_pending();
        if(s_was_connected)__atomic_fetch_add(&s_reconnects,1,__ATOMIC_RELAXED);
        __atomic_store_n(&s_connected,true,__ATOMIC_RELEASE);
        s_last_socket_error=0;
        s_was_connected=true;
        ESP_LOGI(TAG,"Connected to Beast TCP receiver");
        int64_t last_loop=esp_timer_get_time();
        while(wifi_station_is_connected() && bench_enabled()
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
              && remote_wireguard_peer_up()
#endif
              ){
            uint32_t gap=beast_elapsed(last_loop);
            beast_peak(&s_sender_gap_peak_us,gap);
            beast_peak(&interval_sender_gap,gap);
            last_loop=esp_timer_get_time();
            if(xQueueReceive(s_frames,&frame,pdMS_TO_TICKS(100))!=pdTRUE)continue;
            size_t n=0;
            unsigned count=0, drained=0;
            do {
                ++drained;
                uint32_t age=beast_elapsed(frame.rx_time_us);
                beast_peak(&s_queue_age_peak_us,age);
                beast_peak(&interval_capture_age,age);
                size_t len=encode(&frame,buf+n,sizeof(buf)-n);
                if(len){n+=len;ends[count++]=n;}
                else __atomic_fetch_add(&s_failed_frames,1,__ATOMIC_RELAXED);
            }while(drained<BEAST_BATCH_FRAMES && xQueueReceive(s_frames,&frame,0)==pdTRUE);
            if(!count)continue;
            __atomic_store_n(&s_inflight,count,__ATOMIC_RELAXED);
            __atomic_fetch_add(&s_batches,1,__ATOMIC_RELAXED);
            size_t offset=0;
            unsigned completed=0;
            int64_t started=esp_timer_get_time();
            while(offset<n){
                if(!wifi_station_is_connected() || !bench_enabled()
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
                   || !remote_wireguard_peer_up()
#endif
                   ){s_last_socket_error=ENETDOWN;break;}
                if(esp_timer_get_time()-started>=BEAST_WRITE_DEADLINE_US){
                    s_last_socket_error=ETIMEDOUT;break;
                }
                int64_t call_start=esp_timer_get_time();
                int written=send(fd,buf+offset,n-offset,0);
                int err=errno;
                beast_peak(&s_write_peak_us,beast_elapsed(call_start));
                __atomic_fetch_add(&s_write_calls,1,__ATOMIC_RELAXED);
                if(written>0){
                    if((size_t)written<n-offset)__atomic_fetch_add(&s_partial_writes,1,__ATOMIC_RELAXED);
                    offset+=(size_t)written;
                    unsigned before=completed;
                    while(completed<count && ends[completed]<=offset)++completed;
                    if(completed>before){
                        __atomic_fetch_add(&s_sent,completed-before,__ATOMIC_RELAXED);
                        __atomic_store_n(&s_inflight,count-completed,__ATOMIC_RELAXED);
                        s_last_send_uptime_s=(uint32_t)(esp_timer_get_time()/1000000ULL);
                    }
                    continue;
                }
                if(written<0 && err==EINTR)continue;
                if(written<0 && (err==EAGAIN||err==EWOULDBLOCK)){
                    __atomic_fetch_add(&s_backpressure,1,__ATOMIC_RELAXED);
                    fd_set writes;
                    FD_ZERO(&writes);FD_SET(fd,&writes);
                    struct timeval wait={.tv_sec=0,.tv_usec=50000};
                    int ready=select(fd+1,NULL,&writes,NULL,&wait);
                    if(ready>=0 || errno==EINTR)continue;
                    s_last_socket_error=errno;break;
                }
                s_last_socket_error=written==0?EPIPE:err;
                break;
            }
            __atomic_store_n(&s_inflight,0u,__ATOMIC_RELAXED);
            if(offset!=n){
                __atomic_fetch_add(&s_failed_frames,count-completed,__ATOMIC_RELAXED);
                __atomic_fetch_add(&s_failures,1,__ATOMIC_RELAXED);
                break;
            }
        }
        __atomic_store_n(&s_connected,false,__ATOMIC_RELEASE);
        discard_pending();
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
        vpn_close(fd);
#else
        close(fd);
#endif
        vTaskDelay(pdMS_TO_TICKS(500));
#endif
    }
}

/* Optional read-only status feedback. A fixed-size snapshot, no history.
 * All I/O lives on a separate low-priority task, never on the RF path. */
static portMUX_TYPE s_feedback_lock=portMUX_INITIALIZER_UNLOCKED;
static int64_t s_feedback_us;
static unsigned s_feedback_state;
static uint32_t s_feedback_connection;
static void feedback_publish(unsigned state,uint32_t connection){
    taskENTER_CRITICAL(&s_feedback_lock);
    s_feedback_connection=connection;
    s_feedback_state=state;
    s_feedback_us=esp_timer_get_time();
    taskEXIT_CRITICAL(&s_feedback_lock);
}
const char *remote_beast_mlat_sync(void){
    if(!remote_beast_mlat_enabled())return "disabled";
    if(!wifi_station_is_connected() || !__atomic_load_n(&s_connected,__ATOMIC_ACQUIRE))return "unknown";
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
    if(!remote_wireguard_peer_up())return "unknown";
#endif
    taskENTER_CRITICAL(&s_feedback_lock);
    unsigned state=s_feedback_state;
    uint32_t connection=s_feedback_connection;
    int64_t age=esp_timer_get_time()-s_feedback_us;
    taskEXIT_CRITICAL(&s_feedback_lock);
    if(connection!=__atomic_load_n(&s_reconnects,__ATOMIC_RELAXED) ||
       age<0 || age>30000000LL)return "unknown";
    return state==1?"synchronized":state==2?"synchronizing":state==3?"disconnected":"unknown";
}
/* A valid prefix followed by NUL and extra bytes is not a status line. */
static bool feedback_reply(const char *reply,size_t got,unsigned *state){
    *state=0;
    if(!got || reply[got-1]!='\n' || memchr(reply,0,got))return false;
    /* The caller reserves a trailing zero byte. */
    if(!strcmp(reply,"synchronized\n"))*state=1;
    else if(!strcmp(reply,"synchronizing\n"))*state=2;
    else if(!strcmp(reply,"disconnected\n"))*state=3;
    else if(strcmp(reply,"unknown\n"))return false;
    return true;
}
/* One absolute deadline across connect, write and read. */
static bool feedback_wait(int fd,bool writing,int64_t deadline){
    int64_t left=deadline-esp_timer_get_time();
    if(left<=0)return false;
    struct timeval tv={.tv_sec=left/1000000,.tv_usec=left%1000000};
    fd_set f;FD_ZERO(&f);FD_SET(fd,&f);
    return select(fd+1,writing?NULL:&f,writing?&f:NULL,NULL,&tv)>0;
}
/* Only the feedback worker writes these counters. Never log configuration or payloads. */
static uint32_t fb_attempts, fb_success, fb_failures;
static int64_t fb_last_success;
static const char *fb_stage;
static int fb_error;
static unsigned feedback_poll(void){
    fb_error=0;
    fb_stage="mlat_disabled"; if(!remote_beast_mlat_enabled())return 0;
    fb_stage="wifi_down"; if(!wifi_station_is_connected())return 0;
    fb_stage="beast_down"; if(!__atomic_load_n(&s_connected,__ATOMIC_ACQUIRE))return 0;
    char host[48]={0},portstr[8]={0},token[65]={0};
    uint16_t unused=0;
    nvs_handle_t n;
    fb_stage="config_open"; if(nvs_open("web_cfg",NVS_READONLY,&n)!=ESP_OK)return 0;
    size_t len=sizeof(portstr);
    bool ok=read_destination(n,host,&unused);
    esp_err_t port_err=nvs_get_str(n,"mlat_fb_port",portstr,&len);
    nvs_close(n);
    fb_stage="destination_invalid"; if(!ok)return 0;
    fb_stage="feedback_disabled"; if(port_err==ESP_ERR_NVS_NOT_FOUND || (port_err==ESP_OK && !portstr[0]))return 0;
    fb_stage="port_invalid"; if(port_err!=ESP_OK || strspn(portstr,"0123456789")!=strlen(portstr))return 0;
    long port=strtol(portstr,NULL,10);
    if(port<1 || port>65535)return 0;
    fb_stage="credential_invalid";
    if(device_security_get_secret("mlat_fb_token",token,sizeof(token))!=ESP_OK ||
       strlen(token)!=64 || strspn(token,"0123456789abcdef")!=64){
        volatile char *v=token;for(unsigned i=0;i<sizeof(token);++i)v[i]=0;
        return 0;
    }
    ++fb_attempts;
    unsigned state=0;
    int fd=-1;
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
    bool lease=false;
#endif
    struct sockaddr_in target={.sin_family=AF_INET,.sin_port=htons((uint16_t)port)};
    fb_stage="destination_invalid";
    if(inet_pton(AF_INET,host,&target.sin_addr)!=1)goto done;
    uint32_t ip=ntohl(target.sin_addr.s_addr);
    if(!(ip>>24==10 || ip>>20==0xac1 || ip>>16==0xc0a8))goto done;
    fb_stage="socket_create";
    fd=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if(fd<0){fb_error=errno;goto done;}
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
    char name[16]={0},source_ip[16]={0};
    fb_stage="vpn_lease";
    if(!remote_wireguard_acquire_route(target.sin_addr.s_addr,name,source_ip))goto done;
    lease=true;
    struct ifreq iface={0};
    struct linger abortive={.l_onoff=1,.l_linger=0};
    struct sockaddr_in source={.sin_family=AF_INET};
    fb_stage="vpn_interface"; if(strlen(name)>=sizeof(iface.ifr_name))goto done;
    memcpy(iface.ifr_name,name,strlen(name)+1);
    fb_stage="socket_linger"; if(setsockopt(fd,SOL_SOCKET,SO_LINGER,&abortive,sizeof(abortive))!=0){fb_error=errno;goto done;}
    fb_stage="socket_interface"; if(setsockopt(fd,SOL_SOCKET,SO_BINDTODEVICE,&iface,sizeof(iface))!=0){fb_error=errno;goto done;}
    fb_stage="vpn_source"; if(inet_pton(AF_INET,source_ip,&source.sin_addr)!=1)goto done;
    fb_stage="socket_bind"; if(bind(fd,(struct sockaddr*)&source,sizeof(source))!=0){fb_error=errno;goto done;}
    fb_stage="vpn_down"; if(!remote_wireguard_peer_up())goto done;
#endif
    fb_stage="socket_nonblocking";
    int flags=fcntl(fd,F_GETFL,0);
    if(flags<0 || fcntl(fd,F_SETFL,flags|O_NONBLOCK)<0){fb_error=errno;goto done;}
    int64_t deadline=esp_timer_get_time()+2000000LL;
    fb_stage="tcp_connect";
    if(connect(fd,(struct sockaddr*)&target,sizeof(target))!=0){
        if(errno!=EINPROGRESS){fb_error=errno;goto done;}
        fb_stage="tcp_connect_wait";
        if(!feedback_wait(fd,true,deadline)){fb_error=ETIMEDOUT;goto done;}
        fb_stage="tcp_connect_result";
        int error=0;socklen_t size=sizeof(error);
        if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&size)!=0){fb_error=errno;goto done;}
        if(error){fb_error=error;goto done;}
    }
    fb_stage="token_write";
    token[64]='\n';
    size_t sent=0;
    while(sent<65 && feedback_wait(fd,true,deadline)){
        int count=send(fd,token+sent,65-sent,0);
        if(count>0)sent+=(size_t)count;
        else if(count==0 || (errno!=EAGAIN && errno!=EWOULDBLOCK && errno!=EINTR))break;
    }
    if(sent!=65)goto done;
    fb_stage="reply_missing_or_invalid";
    char reply[32]={0};size_t got=0;
    while(got<sizeof(reply)-1 && feedback_wait(fd,false,deadline)){
        int count=recv(fd,reply+got,sizeof(reply)-1-got,0);
        if(count>0){got+=(size_t)count;if(memchr(reply,'\n',got))break;}
        else if(count==0 || (errno!=EAGAIN && errno!=EWOULDBLOCK && errno!=EINTR))break;
    }
    bool valid=feedback_reply(reply,got,&state);
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
    if(!remote_wireguard_peer_up()){state=0;valid=false;fb_stage="vpn_down";}
#endif
    if(valid){fb_stage="response_ok";++fb_success;fb_last_success=esp_timer_get_time();}
done:
    if(strcmp(fb_stage,"response_ok"))++fb_failures;
    {volatile char *v=token;for(unsigned i=0;i<sizeof(token);++i)v[i]=0;}
    if(fd>=0){
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
        if(lease)vpn_close(fd);else close(fd);
#else
        close(fd);
#endif
    }
    return state;
}
static void feedback_worker(void *arg){
    (void)arg;
    ESP_LOGI("mlat_feedback","Worker started");
    const char *previous=NULL;
    unsigned cycle=0;
    for(;;){
        /* A response from before a reconnect cannot establish current sync. */
        uint32_t connection=__atomic_load_n(&s_reconnects,__ATOMIC_RELAXED);
        unsigned state=feedback_poll();
        feedback_publish(state,connection);
        ++cycle;
        if(!previous || strcmp(previous,fb_stage) || (cycle % 6u)==0){
            long age=fb_last_success?(long)((esp_timer_get_time()-fb_last_success)/1000000LL):-1L;
            ESP_LOGI("mlat_feedback","stage=%s errno=%d attempts=%lu success=%lu failures=%lu last_success_age_s=%ld state=%u",
                     fb_stage,fb_error,(unsigned long)fb_attempts,(unsigned long)fb_success,(unsigned long)fb_failures,age,state);
            previous=fb_stage;
        }
        vTaskDelay(pdMS_TO_TICKS(10000));
    }
}

esp_err_t remote_beast_start(void)
{
    if (s_frames) return ESP_OK;
    remote_beast_reload_policy();
    s_frames = xQueueCreate(CONFIG_ADSBIN_REMOTE_QUEUE, sizeof(modes_frame_t));
    if (!s_frames) return ESP_ERR_NO_MEM;
    if (xTaskCreatePinnedToCore(sender, "beast_tcp", 5120, NULL, 6, NULL, 1) != pdPASS){
        vQueueDelete(s_frames);s_frames=NULL;return ESP_ERR_NO_MEM;
    }
    if(xTaskCreatePinnedToCore(feedback_worker,"mlat_feedback",4096,NULL,3,NULL,1)!=pdPASS)
        ESP_LOGW(TAG,"MLAT feedback task unavailable");
    return ESP_OK;
}
void remote_beast_offer(const modes_frame_t *f)
{
    if (!f || !s_frames) return;
    /* Never build a backlog while the link is offline or forwarding disabled.
     * The decode task must remain non-blocking regardless of network state. */
    if (!wifi_station_is_connected() || !__atomic_load_n(&s_connected,__ATOMIC_ACQUIRE)) {
        __atomic_fetch_add(&s_discarded, 1, __ATOMIC_RELAXED);
        return;
    }
    if(xQueueSend(s_frames,f,0)!=pdTRUE){
        __atomic_fetch_add(&s_dropped,1,__ATOMIC_RELAXED);
        beast_peak(&s_queue_peak,CONFIG_ADSBIN_REMOTE_QUEUE);
    }else beast_peak(&s_queue_peak,(uint32_t)uxQueueMessagesWaiting(s_frames));
}
#else
const char *remote_beast_mlat_sync(void) { return "disabled"; }
void remote_beast_reload_policy(void) { }
esp_err_t remote_beast_start(void) { return ESP_ERR_NOT_SUPPORTED; }
void remote_beast_offer(const modes_frame_t *f) { (void)f; }
#endif

remote_beast_interval_t remote_beast_take_interval(void)
{
    remote_beast_interval_t value={0};
#if defined(CONFIG_ADSBIN_REMOTE_ENABLE) || defined(CONFIG_ADSBIN_WEB_HTTP_CONFIG)
    value.capture_age_us=__atomic_exchange_n(&interval_capture_age,0,__ATOMIC_RELAXED);
    value.sender_gap_us=__atomic_exchange_n(&interval_sender_gap,0,__ATOMIC_RELAXED);
#endif
    return value;
}

void remote_beast_get_stats(remote_beast_stats_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
#if defined(CONFIG_ADSBIN_REMOTE_ENABLE) || defined(CONFIG_ADSBIN_WEB_HTTP_CONFIG)
    out->enabled = bench_enabled();
    out->connected = __atomic_load_n(&s_connected,__ATOMIC_ACQUIRE);
    out->sent = __atomic_load_n(&s_sent, __ATOMIC_RELAXED);
    out->dropped = __atomic_load_n(&s_dropped, __ATOMIC_RELAXED);
    out->connect_attempts = __atomic_load_n(&s_attempts, __ATOMIC_RELAXED);
    out->failures = __atomic_load_n(&s_failures, __ATOMIC_RELAXED);
    out->reconnects = __atomic_load_n(&s_reconnects, __ATOMIC_RELAXED);
    out->discarded_offline = __atomic_load_n(&s_discarded, __ATOMIC_RELAXED);
    out->last_send_uptime_s = s_last_send_uptime_s;
    out->last_socket_error = s_last_socket_error;
    out->queued = s_frames ? (uint32_t)uxQueueMessagesWaiting(s_frames) : 0;
#define BEAST_STAT(field,var) out->field=__atomic_load_n(&var,__ATOMIC_RELAXED)
    BEAST_STAT(queue_peak_sampled,s_queue_peak);
    BEAST_STAT(write_max_us,s_write_peak_us);
    BEAST_STAT(queue_age_max_us,s_queue_age_peak_us);
    BEAST_STAT(sender_gap_max_us,s_sender_gap_peak_us);
    BEAST_STAT(write_calls,s_write_calls);
    BEAST_STAT(backpressure,s_backpressure);
    BEAST_STAT(partial_writes,s_partial_writes);
    BEAST_STAT(failed_frames,s_failed_frames);
    BEAST_STAT(batches,s_batches);
    BEAST_STAT(inflight,s_inflight);
#undef BEAST_STAT
#endif
}

