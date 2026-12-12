/* ADSBin v1 embedded status web server.
 * Deliberately READ-ONLY: credentials and private keys cannot be submitted over
 * plaintext HTTP. All reads run on networking tasks, away from the USB/DSP path.
 */
#include "web_ui.h"
#include "web_auth.h"
#include "device_security.h"
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <stdint.h>
#include "esp_http_server.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "esp_system.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "cJSON.h"
#include <string.h>
#include "usb_rtlsdr.h"
#include "demod1090.h"
#include "status.h"
#include "wifi_link.h"
#include "wifi_station.h"
#include "remote_beast.h"
#include "remote_wireguard.h"
#include "receiver_ref.h"
#include "nvs.h"
#include <errno.h>

static const char *TAG = "web_ui";

/* HTTP server task owns this bounded history. Do not capture arbitrary log
 * strings, secrets, or network addresses. No flash writes or RF task hooks.
 * A sample is recorded on status requests, on state change or every 30s. */
#define DIAG_SAMPLES 96
typedef struct {
    uint32_t uptime_s, free_internal, min_internal, free_psram;
    uint32_t wifi_disconnects, wg_attempts, wg_reconnects, beast_failures;
    int32_t wg_error;
    uint8_t wifi, vpn, beast, rf;
} diag_sample_t;
static diag_sample_t s_diag[DIAG_SAMPLES];
static unsigned s_diag_next, s_diag_count;
static void diag_record(bool wifi, uint32_t wifi_disconnects,
                        const remote_wireguard_status_t *vpn,
                        const remote_beast_stats_t *beast, bool rf)
{
    diag_sample_t v = {
        .uptime_s = (uint32_t)(esp_timer_get_time()/1000000ULL),
        .free_internal = heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
        .min_internal = heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
        .free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT),
        .wifi_disconnects = wifi_disconnects,
        .wg_attempts = vpn->attempts, .wg_reconnects = vpn->reconnects,
        .beast_failures = beast->failures, .wg_error = vpn->last_error,
        .wifi = wifi, .vpn = vpn->connected, .beast = beast->connected, .rf = rf
    };
    if (s_diag_count) {
        const diag_sample_t *last = &s_diag[(s_diag_next+DIAG_SAMPLES-1)%DIAG_SAMPLES];
        if (v.uptime_s-last->uptime_s < 30 &&
            v.wifi==last->wifi && v.vpn==last->vpn && v.beast==last->beast &&
            v.rf==last->rf && v.wifi_disconnects==last->wifi_disconnects &&
            v.wg_attempts==last->wg_attempts && v.wg_reconnects==last->wg_reconnects &&
            v.beast_failures==last->beast_failures && v.wg_error==last->wg_error)
            return;
    }
    s_diag[s_diag_next]=v;
    s_diag_next=(s_diag_next+1)%DIAG_SAMPLES;
    if (s_diag_count<DIAG_SAMPLES) s_diag_count++;
}

static esp_err_t diagnostics_get(httpd_req_t *req)
{
    if (!web_auth_require(req)) return ESP_OK;
    const esp_app_desc_t *app = esp_app_get_description();
    cJSON *root = cJSON_CreateObject();
    if (!root) return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    char hash[65];
    for (unsigned j=0;j<32;j++) snprintf(hash+2*j,3,"%02x",(unsigned)app->app_elf_sha256[j]);
    cJSON_AddStringToObject(root,"firmware_version",app->version);
    cJSON_AddStringToObject(root,"project",app->project_name);
    cJSON_AddStringToObject(root,"idf_version",app->idf_ver);
    cJSON_AddStringToObject(root,"build_date",app->date);
    cJSON_AddStringToObject(root,"build_time",app->time);
    cJSON_AddStringToObject(root,"elf_sha256",hash);
    cJSON_AddNumberToObject(root,"reset_reason",esp_reset_reason());
    cJSON_AddNumberToObject(root,"uptime_s",(double)(esp_timer_get_time()/1000000ULL));
    cJSON_AddNumberToObject(root,"free_internal",heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(root,"min_internal",heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(root,"largest_internal_block",heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(root,"free_psram",heap_caps_get_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    cJSON_AddNumberToObject(root,"min_psram",heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
    cJSON_AddStringToObject(root,"history_kind","Authenticated status-poll samples; volatile, not serial logs");
    cJSON_AddNumberToObject(root,"history_capacity",DIAG_SAMPLES);
    cJSON_AddNumberToObject(root,"history_count",s_diag_count);
    cJSON *samples=cJSON_AddArrayToObject(root,"history");
    bool ok=samples!=NULL;
    for(unsigned j=0;ok && j<s_diag_count;j++) {
        const diag_sample_t *v=&s_diag[(s_diag_next+DIAG_SAMPLES-s_diag_count+j)%DIAG_SAMPLES];
        cJSON *sample=cJSON_CreateObject();
        if(!sample) {ok=false;break;}
        ok=cJSON_AddNumberToObject(sample,"uptime_s",v->uptime_s) &&
           cJSON_AddNumberToObject(sample,"free_internal",v->free_internal) &&
           cJSON_AddNumberToObject(sample,"min_internal",v->min_internal) &&
           cJSON_AddNumberToObject(sample,"free_psram",v->free_psram) &&
           cJSON_AddNumberToObject(sample,"wifi_disconnects",v->wifi_disconnects) &&
           cJSON_AddNumberToObject(sample,"wg_attempts",v->wg_attempts) &&
           cJSON_AddNumberToObject(sample,"wg_reconnects",v->wg_reconnects) &&
           cJSON_AddNumberToObject(sample,"beast_failures",v->beast_failures) &&
           cJSON_AddNumberToObject(sample,"wg_error",v->wg_error) &&
           cJSON_AddBoolToObject(sample,"wifi",v->wifi) &&
           cJSON_AddBoolToObject(sample,"vpn",v->vpn) &&
           cJSON_AddBoolToObject(sample,"beast",v->beast) &&
           cJSON_AddBoolToObject(sample,"rf",v->rf);
        if(ok) ok=cJSON_AddItemToArray(samples,sample);
        if(!ok)cJSON_Delete(sample);
    }
    char *body=ok?cJSON_PrintUnformatted(root):NULL;
    cJSON_Delete(root);
    if(!body)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    httpd_resp_set_type(req,"application/json; charset=utf-8");
    esp_err_t err=httpd_resp_sendstr(req,body);
    free(body);
    return err;
}

static esp_err_t reboot_post(httpd_req_t *req)
{
    if(!web_auth_require(req))return ESP_OK;
    /* Exact small JSON confirmation; no GET or factory reset action. */
    char body[65]={0};
    if(req->content_len<2 || req->content_len>=sizeof(body))
        return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Expected reboot confirmation");
    size_t got=0;
    while(got<req->content_len) {
        int n=httpd_req_recv(req,body+got,req->content_len-got);
        if(n<=0)return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Incomplete request");
        got+=(size_t)n;
    }
    const char *end=NULL;
    cJSON *obj=cJSON_ParseWithLengthOpts(body,got+1,&end,1);
    bool confirmed=cJSON_IsObject(obj) && cJSON_GetArraySize(obj)==1 &&
        cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(obj,"confirm"));
    cJSON_Delete(obj);
    if(!confirmed)return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Expected confirm: true");
    esp_err_t err=device_security_request_restart();
    if(err!=ESP_OK)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Restart not scheduled");
    ESP_LOGI(TAG,"Authenticated restart requested");
    httpd_resp_set_type(req,"application/json");
    return httpd_resp_sendstr(req,"{\"restart_scheduled\":true}");
}
static httpd_handle_t s_server = NULL;
static size_t (*s_aircraft_count)(void) = NULL;
static traffic_handle_t s_traffic = NULL;
#ifdef CONFIG_ADSBIN_WEB_HTTP_CONFIG
extern esp_err_t web_ui_http_config_register(httpd_handle_t server);
#endif
extern const char index_html_start[] asm("_binary_index_html_start");
extern const char index_html_end[] asm("_binary_index_html_end");

static esp_err_t page_get(httpd_req_t *req)
{
    if(!web_auth_local(req,false)) { httpd_resp_set_status(req,"403 Forbidden"); return httpd_resp_sendstr(req,"Local management only"); }
    web_auth_headers(req);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, index_html_start, (int)(index_html_end - index_html_start));
}

esp_err_t web_ui_status_get(httpd_req_t *req)
{
    if(!web_auth_require(req)) return ESP_OK;
    usb_rtlsdr_status_t receiver = {0};
    usb_rtlsdr_stats_t usb = {0};
    demod1090_stats_t demod = {0};
    bool present = usb_rtlsdr_get_status(&receiver) == ESP_OK && receiver.device_present;
    (void)usb_rtlsdr_get_stats(&usb);
    demod1090_get_stats(&demod);
    float temp_c = NAN;
    (void)status_get_temperature(&temp_c);
    char temp_json[28];
    if (isfinite(temp_c)) {
        snprintf(temp_json, sizeof(temp_json), "%.1f", (double)temp_c);
    } else {
        snprintf(temp_json, sizeof(temp_json), "null");
    }

    wifi_station_snapshot_t station = {0};
    wifi_station_get_snapshot(&station);
    remote_beast_stats_t beast = {0};
    remote_beast_get_stats(&beast);
    const char *mlat_timestamps_enabled = remote_beast_mlat_enabled() ? "true" : "false";
    const char *mlat_supported = remote_beast_mlat_supported() ? "true" : "false";
    traffic_stats_t traffic = {0};
    bool traffic_ok = s_traffic && traffic_get_stats(s_traffic, &traffic) == ESP_OK;
    char messages_json[24], range_json[32];
    if (traffic_ok) snprintf(messages_json, sizeof(messages_json), "%llu",
        (unsigned long long)(traffic.total_new + traffic.total_updated));
    else strcpy(messages_json, "null");
    if (traffic_ok && traffic.peak_range_valid)
        snprintf(range_json, sizeof(range_json), "%.1f", (double)traffic.peak_range_nm);
    else strcpy(range_json, "null");
    remote_wireguard_status_t vpn = {0};
    remote_wireguard_get_status(&vpn);
    diag_record(station.connected, station.disconnects, &vpn, &beast, receiver.streaming);
    char out[2600];
    int n = snprintf(out, sizeof(out),
       "{\"uptime_s\":%llu,\"aircraft\":%u,\"sample_sps\":%lu,"
       "\"uptime_ms\":%llu,\"accepted_messages\":%s,\"peak_range_nm\":%s,"
       "\"mode_s_only\":%u,\"extended_squitter_aircraft\":%u,\"unknown_icao\":%llu,"
       "\"usb_present\":%s,\"streaming\":%s,"
       "\"configured_freq_hz\":%lu,\"pll_lo_hz\":%lu,\"pll_locked\":%s,"
       "\"mlat_timestamps_enabled\":%s,\"mlat_supported\":%s,\"mlat_configured\":%s,\"beast_configured\":%s,"
       "\"usb_drops\":%llu,\"dsp_drops\":%llu,"
       "\"usb_stalls\":%lu,\"usb_resets\":%lu,"
       "\"usb_bytes\":%llu,\"usb_urbs\":%llu,"
       "\"preambles\":%llu,\"frames\":%llu,"
       "\"candidates_incomplete\":%llu,"
       "\"candidates_unsupported_df\":%llu,"
       "\"candidates_crc_failed\":%llu,"
       "\"frames_validated\":%llu,"
       "\"adsb_validated\":%llu,"
       "\"frame_queue_drops\":%llu,"
       "\"temperature_c\":%s,\"access_point\":%s,\"station_connected\":%s,"
       "\"station_connecting\":%s,\"station_ip\":\"%s\",\"station_rssi\":%d,"
       "\"wifi_attempts\":%lu,\"wifi_disconnects\":%lu,\"wifi_last_reason\":%lu,"
       "\"beast_enabled\":%s,\"beast_connected\":%s,\"beast_sent\":%lu,"
       "\"beast_dropped\":%lu,\"beast_attempts\":%lu,\"beast_failures\":%lu,"
       "\"beast_reconnects\":%lu,\"beast_discarded_offline\":%lu,"
       "\"beast_last_send_uptime_s\":%lu,\"beast_queued\":%lu,\"beast_last_socket_error\":%d,"
       "\"wg_supported\":%s,\"wg_enabled\":%s,\"wg_connected\":%s,\"wg_configured\":%s,"
       "\"wg_remote_web_supported\":%s,\"wg_state\":\"%s\",\"wg_last_error\":%ld,"
       "\"wg_attempts\":%lu,\"wg_reconnects\":%lu,\"wg_last_handshake\":%lld,"
       "\"wg_tunnel_ip\":\"%s\",\"wg_endpoint_ip\":\"%s\"}",
       (unsigned long long)(esp_timer_get_time() / 1000000),
       (unsigned)(s_aircraft_count ? s_aircraft_count() : 0u),
       (unsigned long)usb.measured_sps,
       (unsigned long long)(esp_timer_get_time() / 1000),
       messages_json, range_json,
       (unsigned)traffic.mode_s_only_count,(unsigned)traffic.extended_squitter_count,
       (unsigned long long)demod.candidates_unknown_icao,
       present ? "true" : "false",
       receiver.streaming ? "true" : "false",
       (unsigned long)receiver.configured_freq_hz,
       (unsigned long)receiver.pll_lo_hz,
       receiver.pll_lock_known ? (receiver.pll_locked ? "true" : "false") : "null",
       mlat_timestamps_enabled, mlat_supported,
       remote_beast_mlat_configured() ? "true" : "false",
       remote_beast_destination_configured() ? "true" : "false",
       (unsigned long long)usb.overflow_drops,
       (unsigned long long)demod.iq_blocks_dropped,
       (unsigned long)usb.usb_stall_count,
       (unsigned long)usb.reset_count,
       (unsigned long long)usb.total_bytes,
       (unsigned long long)usb.urb_completions,
       (unsigned long long)demod.preambles_detected,
       (unsigned long long)demod.frames_emitted,
       (unsigned long long)demod.candidates_incomplete,
       (unsigned long long)demod.candidates_unsupported_df,
       (unsigned long long)demod.candidates_crc_failed,
       (unsigned long long)demod.frames_validated,
       (unsigned long long)(demod.validated_df[17] + demod.validated_df[18]),
       (unsigned long long)demod.queue_overflows,
       temp_json,
       wifi_link_is_up() ? "true" : "false",
       station.connected ? "true" : "false",
       station.connecting ? "true" : "false",
       station.ip, station.rssi,
       (unsigned long)station.attempts,
       (unsigned long)station.disconnects,
       (unsigned long)station.last_reason,
       beast.enabled ? "true" : "false", beast.connected ? "true" : "false",
       (unsigned long)beast.sent, (unsigned long)beast.dropped,
       (unsigned long)beast.connect_attempts, (unsigned long)beast.failures,
       (unsigned long)beast.reconnects, (unsigned long)beast.discarded_offline,
       (unsigned long)beast.last_send_uptime_s, (unsigned long)beast.queued,
       beast.last_socket_error,
       vpn.supported?"true":"false", vpn.enabled?"true":"false", vpn.connected?"true":"false",
       vpn.configured?"true":"false", vpn.remote_web_supported?"true":"false", vpn.state?vpn.state:"unknown",
       (long)vpn.last_error, (unsigned long)vpn.attempts, (unsigned long)vpn.reconnects,
       (long long)vpn.last_handshake, vpn.tunnel_ip, vpn.endpoint_ip);
    if (n < 0 || (size_t)n >= sizeof(out)) {
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Snapshot overflow");
    }
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    return httpd_resp_send(req, out, n);
}


/* Snapshot only lightweight identifiers. This callback executes under the
 * traffic lock, so it must never allocate, log, or perform network I/O. */
#define WEB_AIRCRAFT_LIMIT 64
typedef struct {
    uint32_t icao;
    bool has_callsign;
    char callsign[ADSB_CALLSIGN_LEN];
    bool position_valid;
    bool has_extended_squitter;
    bool has_squawk;
    uint16_t squawk;
    double lat_deg, lon_deg;
    bool has_altitude, altitude_is_geometric;
    int32_t altitude_ft;
    bool has_velocity;
    uint16_t ground_speed_kt, track_deg;
    bool has_vertical_rate;
    int16_t vertical_rate_fpm;
    bool has_relative;
    float range_nm, bearing_deg;
    uint16_t msg_count;
    uint8_t category;
    bool has_category;
    int64_t last_seen_us;
} web_aircraft_t;
typedef struct {
    web_aircraft_t items[WEB_AIRCRAFT_LIMIT];
    size_t count;
} web_aircraft_list_t;
static bool collect_aircraft(const traffic_target_t *target, void *ctx)
{
    web_aircraft_list_t *list=(web_aircraft_list_t *)ctx;
    if(list->count>=WEB_AIRCRAFT_LIMIT) return false;
    web_aircraft_t *item=&list->items[list->count++];
    item->icao=target->icao & 0x00FFFFFFu;
    item->has_callsign=target->has_callsign;
    memcpy(item->callsign,target->callsign,sizeof(item->callsign));
    item->callsign[sizeof(item->callsign)-1]='\0';
    item->position_valid=target->position_valid;
    item->has_extended_squitter=target->has_extended_squitter;
    item->has_squawk=target->has_squawk;
    item->squawk=target->squawk;
    item->lat_deg=target->lat_deg;
    item->lon_deg=target->lon_deg;
    item->has_altitude=target->has_altitude;
    item->altitude_is_geometric=target->altitude_is_geometric;
    item->altitude_ft=target->altitude_ft;
    item->has_velocity=target->has_velocity;
    item->ground_speed_kt=target->ground_speed_kt;
    item->track_deg=target->track_deg;
    item->has_vertical_rate=target->has_vertical_rate;
    item->vertical_rate_fpm=target->vertical_rate_fpm;
    item->has_relative=target->has_relative;
    item->range_nm=target->range_nm;
    item->bearing_deg=target->bearing_deg;
    item->msg_count=target->msg_count;
    item->has_category=target->has_category;
    item->category=(uint8_t)target->emitter_category;
    item->last_seen_us=target->last_seen_us;
    return list->count<WEB_AIRCRAFT_LIMIT;
}
static esp_err_t aircraft_get(httpd_req_t *req)
{
    if(!web_auth_public_read(req))return ESP_OK;
    if(!s_traffic)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Traffic unavailable");
    web_aircraft_list_t *list=calloc(1,sizeof(*list));
    if(!list)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    size_t total=traffic_count(s_traffic);
    esp_err_t err=traffic_iterate(s_traffic,collect_aircraft,list,NULL);
    if(err!=ESP_OK){free(list);return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Traffic snapshot failed");}
    cJSON *root=cJSON_CreateObject();
    cJSON *planes=root?cJSON_AddArrayToObject(root,"aircraft"):NULL;
    if(!planes){cJSON_Delete(root);free(list);return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");}
    cJSON_AddNumberToObject(root,"total",(double)total);
    cJSON_AddBoolToObject(root,"truncated",total>list->count);
    for(size_t i=0;i<list->count;i++){
        const web_aircraft_t *item=&list->items[i];
        cJSON *entry=cJSON_CreateObject();
        if(!entry){err=ESP_ERR_NO_MEM;break;}
        char icao[7];
        snprintf(icao,sizeof(icao),"%06lX",(unsigned long)item->icao);
        cJSON_AddStringToObject(entry,"icao",icao);
        /* The identification field originates in RF data. Accept only the
         * expected flight-id alphabet to avoid rendering control characters. */
        char ident[ADSB_CALLSIGN_LEN]={0};
        if(item->has_callsign){
            for(unsigned j=0;j<ADSB_CALLSIGN_LEN-1 && item->callsign[j];j++){
                char c=item->callsign[j];
                if((c>='A'&&c<='Z')||(c>='0'&&c<='9')||c==' '||c=='-')
                    ident[j]=c;
                else
                    ident[j]=' ';
            }
        }
        cJSON_AddStringToObject(entry,"callsign",ident);
        cJSON_AddBoolToObject(entry,"extended_squitter",item->has_extended_squitter);
        if(item->has_squawk){char sq[5];snprintf(sq,sizeof(sq),"%04X",(unsigned)item->squawk);cJSON_AddStringToObject(entry,"squawk",sq);}
        if(item->position_valid) {
            cJSON_AddNumberToObject(entry,"latitude",item->lat_deg);
            cJSON_AddNumberToObject(entry,"longitude",item->lon_deg);
        }
        if(item->has_altitude){
            cJSON_AddNumberToObject(entry,"altitude_ft",item->altitude_ft);
            cJSON_AddBoolToObject(entry,"altitude_geometric",item->altitude_is_geometric);
        }
        if(item->has_velocity){
            cJSON_AddNumberToObject(entry,"speed_kt",item->ground_speed_kt);
            cJSON_AddNumberToObject(entry,"track_deg",item->track_deg);
        }
        if(item->has_vertical_rate)
            cJSON_AddNumberToObject(entry,"vertical_rate_fpm",item->vertical_rate_fpm);
        if(item->has_relative && isfinite(item->range_nm) && isfinite(item->bearing_deg)){
            cJSON_AddNumberToObject(entry,"range_nm",item->range_nm);
            cJSON_AddNumberToObject(entry,"bearing_deg",item->bearing_deg);
        }
        if(item->has_category)cJSON_AddNumberToObject(entry,"category",item->category);
        cJSON_AddNumberToObject(entry,"messages",item->msg_count);
        int64_t age_us=esp_timer_get_time()-item->last_seen_us;
        cJSON_AddNumberToObject(entry,"last_seen_s",age_us>0?(double)age_us/1000000.0:0);
        cJSON_AddItemToArray(planes,entry);
    }
    free(list);
    char *json=err==ESP_OK?cJSON_PrintUnformatted(root):NULL;
    cJSON_Delete(root);
    if(!json)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"JSON generation failed");
    httpd_resp_set_type(req,"application/json; charset=utf-8");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    httpd_resp_set_hdr(req,"X-Content-Type-Options","nosniff");
    esp_err_t sent=httpd_resp_sendstr(req,json);
    free(json);
    return sent;
}


/* Antenna elevation is separate from the existing persistent receiver_ref lat/lon,
 * retaining compatibility with the validated config schema. Web management
 * keeps antenna settings independent of MLAT timestamp control. */
#define ANTENNA_NVS_NAMESPACE "web_cfg"
#define ANTENNA_ELEVATION_KEY "ant_msl_m"

static bool antenna_elevation_get(float *out_m)
{
    nvs_handle_t n;
    if(nvs_open(ANTENNA_NVS_NAMESPACE,NVS_READONLY,&n)!=ESP_OK)return false;
    float m=0;
    size_t size=sizeof(m);
    esp_err_t err=nvs_get_blob(n,ANTENNA_ELEVATION_KEY,&m,&size);
    nvs_close(n);
    if(err!=ESP_OK || size!=sizeof(m) || !isfinite(m))return false;
    *out_m=m;
    return true;
}
static void antenna_update_reference_altitude(void)
{
    receiver_ref_t ref={0};
    float alt=0;
    if(receiver_ref_get(&ref)!=ESP_OK || !ref.valid ||
       !antenna_elevation_get(&alt))return;
    ref.altitude_m=alt;
    ref.updated_us=esp_timer_get_time();
    if(receiver_ref_update(&ref)==ESP_OK && s_traffic)
        (void)traffic_set_receiver_ref(s_traffic,&ref);
}
// Read-only map origin; never expose antenna elevation, settings or MLAT status.
static esp_err_t map_receiver_get(httpd_req_t *req)
{
    if(!web_auth_public_read(req))return ESP_OK;
    receiver_ref_t ref={0};
    (void)receiver_ref_get(&ref);
    cJSON *root=cJSON_CreateObject();
    if(!root)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    cJSON_AddBoolToObject(root,"position_valid",ref.valid);
    if(ref.valid){
        cJSON_AddNumberToObject(root,"latitude",ref.lat_deg);
        cJSON_AddNumberToObject(root,"longitude",ref.lon_deg);
    }
    char *json=cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if(!json)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    httpd_resp_set_type(req,"application/json; charset=utf-8");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    esp_err_t result=httpd_resp_sendstr(req,json);
    free(json);
    return result;
}

static esp_err_t antenna_get(httpd_req_t *req)
{
    if(!web_auth_require(req))return ESP_OK;
    receiver_ref_t ref={0};
    (void)receiver_ref_get(&ref);
    float alt=0;
    bool has_alt=antenna_elevation_get(&alt);
    cJSON *root=cJSON_CreateObject();
    if(!root)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    cJSON_AddBoolToObject(root,"configured",ref.valid && has_alt);
    cJSON_AddBoolToObject(root,"position_valid",ref.valid);
    if(ref.valid){
        cJSON_AddNumberToObject(root,"latitude",ref.lat_deg);
        cJSON_AddNumberToObject(root,"longitude",ref.lon_deg);
    }
    if(has_alt)cJSON_AddNumberToObject(root,"elevation_m",alt);
    cJSON_AddBoolToObject(root,"mlat_enabled",remote_beast_mlat_enabled());
    cJSON_AddBoolToObject(root,"mlat_supported",remote_beast_mlat_supported());
    cJSON_AddStringToObject(root,"mlat_status",remote_beast_mlat_enabled() ? "Enabled; remote synchronization unknown" : "Disabled");
    char *json=cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if(!json)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    httpd_resp_set_type(req,"application/json; charset=utf-8");
    httpd_resp_set_hdr(req,"Cache-Control","no-store");
    esp_err_t result=httpd_resp_sendstr(req,json);
    free(json);
    return result;
}
static esp_err_t antenna_post(httpd_req_t *req)
{
    if(!web_auth_require(req))return ESP_OK;
    if(req->content_len<=0 || req->content_len>320)
        return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid length");
    char body[321]={0};
    int got=0;
    while(got<req->content_len){
        int n=httpd_req_recv(req,body+got,req->content_len-got);
        if(n<=0)return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Incomplete request");
        got+=n;
    }
    cJSON *obj=cJSON_Parse(body);
    memset(body,0,sizeof(body));
    if(!obj || !cJSON_IsObject(obj)){
        cJSON_Delete(obj);
        return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid JSON");
    }
    const cJSON *lat=cJSON_GetObjectItemCaseSensitive(obj,"latitude");
    const cJSON *lon=cJSON_GetObjectItemCaseSensitive(obj,"longitude");
    const cJSON *elev=cJSON_GetObjectItemCaseSensitive(obj,"elevation_m");
    const cJSON *mlat=cJSON_GetObjectItemCaseSensitive(obj,"mlat_enabled");
    /* Accept the legacy false field as a no-op; MLAT is controlled separately. */
    if(mlat && (!cJSON_IsBool(mlat) || cJSON_IsTrue(mlat))){
        cJSON_Delete(obj);
        return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Use /api/mlat to change MLAT");
    }
    if(!cJSON_IsNumber(lat)||!cJSON_IsNumber(lon)||!cJSON_IsNumber(elev)||
       !isfinite(lat->valuedouble)||!isfinite(lon->valuedouble)||
       !isfinite(elev->valuedouble)||lat->valuedouble < -90||
       lat->valuedouble > 90||lon->valuedouble < -180||
       lon->valuedouble > 180||elev->valuedouble < -500||
       elev->valuedouble > 10000){
        cJSON_Delete(obj);
        return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Invalid antenna coordinates/elevation");
    }
    const double latitude=lat->valuedouble, longitude=lon->valuedouble;
    const float elevation=(float)elev->valuedouble;
    cJSON_Delete(obj);
    /* Save elevation to NVS and lat/lon through the established config service. */
    nvs_handle_t n;
    esp_err_t err=nvs_open(ANTENNA_NVS_NAMESPACE,NVS_READWRITE,&n);
    if(err==ESP_OK){
        err=nvs_set_blob(n,ANTENNA_ELEVATION_KEY,&elevation,sizeof(elevation));
        if(err==ESP_OK)err=nvs_commit(n);
        nvs_close(n);
    }
    if(err!=ESP_OK)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Elevation save failed");
    err=receiver_ref_set_manual(latitude,longitude,true);
    if(err!=ESP_OK)return httpd_resp_send_err(req,HTTPD_500_INTERNAL_SERVER_ERROR,"Reference save failed");
    antenna_update_reference_altitude();
    remote_beast_reload_policy();
    httpd_resp_set_type(req,"application/json; charset=utf-8");
    return httpd_resp_sendstr(req,remote_beast_mlat_enabled() ? "{\"saved\":true,\"mlat_enabled\":true}" : "{\"saved\":true,\"mlat_enabled\":false}");
}

/* Local authenticated runtime policy update. Never changes the sample clock. */
static esp_err_t mlat_post(httpd_req_t *req)
{
    if (!web_auth_require(req)) return ESP_OK;
    if (!remote_beast_mlat_supported())
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "MLAT capability not compiled in");
    if (req->content_len <= 0 || req->content_len > 64)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid length");
    char body[65] = {0};
    size_t got = 0;
    while (got < req->content_len) {
        int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n <= 0) return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Incomplete request");
        got += (size_t)n;
    }
    cJSON *obj = cJSON_ParseWithOpts(body, NULL, true);
    const cJSON *enabled = cJSON_GetObjectItemCaseSensitive(obj, "enabled");
    if (!cJSON_IsObject(obj) || !cJSON_IsBool(enabled) || cJSON_GetArraySize(obj) != 1) {
        cJSON_Delete(obj);
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Expected one boolean enabled field");
    }
    bool target = cJSON_IsTrue(enabled);
    cJSON_Delete(obj);
    if (target && !remote_beast_mlat_configured())
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Save Beast destination and antenna location/elevation first");
    esp_err_t err = remote_beast_set_mlat_enabled(target);
    if (err != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "MLAT preference save failed");
    ESP_LOGI(TAG, "MLAT timestamp output %s", target ? "enabled" : "disabled");
    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, target ? "{\"saved\":true,\"enabled\":true}" : "{\"saved\":true,\"enabled\":false}");
}

esp_err_t web_ui_start(size_t (*aircraft_count)(void), traffic_handle_t traffic)
{
    if (s_server) return ESP_OK;
    if (!device_security_ready()) return ESP_ERR_INVALID_STATE;
    s_aircraft_count = aircraft_count;
    s_traffic = traffic;
    antenna_update_reference_altitude();
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 12288;
    /* traffic_iterate/traffic_set_receiver_ref are Core-1-only by contract. */
    config.core_id = 1;
    config.max_uri_handlers = 28;
    config.recv_wait_timeout = 5;
    config.send_wait_timeout = 5;
    config.lru_purge_enable = true;
#ifdef CONFIG_ADSBIN_REMOTE_WIREGUARD
    /* Bound HTTP clients independently of the larger shared lwIP socket pool. */
    config.max_open_sockets = 8;
#endif
    esp_err_t err = httpd_start(&s_server, &config);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "HTTP server start failed: %s", esp_err_to_name(err));
        return err;
    }
    const httpd_uri_t root = {.uri="/", .method=HTTP_GET, .handler=page_get};
    const httpd_uri_t api = {.uri="/api/status", .method=HTTP_GET, .handler=web_ui_status_get};
    const httpd_uri_t aircraft = {.uri="/api/aircraft", .method=HTTP_GET, .handler=aircraft_get};
    const httpd_uri_t map_receiver = {.uri="/api/map/receiver", .method=HTTP_GET, .handler=map_receiver_get};
    const httpd_uri_t antenna_read = {.uri="/api/antenna", .method=HTTP_GET, .handler=antenna_get};
    const httpd_uri_t antenna_write = {.uri="/api/antenna", .method=HTTP_POST, .handler=antenna_post};
    const httpd_uri_t mlat_write = {.uri="/api/mlat", .method=HTTP_POST, .handler=mlat_post};
    const httpd_uri_t diagnostics = {.uri="/api/system/diagnostics", .method=HTTP_GET, .handler=diagnostics_get};
    const httpd_uri_t reboot = {.uri="/api/system/reboot", .method=HTTP_POST, .handler=reboot_post};
    err = httpd_register_uri_handler(s_server, &root);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_server, &api);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_server, &aircraft);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_server, &map_receiver);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_server, &antenna_read);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_server, &antenna_write);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_server, &mlat_write);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_server, &diagnostics);
    if (err == ESP_OK) err = httpd_register_uri_handler(s_server, &reboot);
    if (err != ESP_OK) {
        httpd_stop(s_server);
        s_server = NULL;
        ESP_LOGE(TAG, "HTTP route setup failed: %s", esp_err_to_name(err));
        return err;
    }
    err=web_auth_register(s_server);
    if(err==ESP_OK)err=web_ota_register(s_server);
    if(err!=ESP_OK) { httpd_stop(s_server); s_server=NULL; return err; }
    ESP_LOGI(TAG, "Authenticated local receiver dashboard on HTTP port 80");
#ifdef CONFIG_ADSBIN_WEB_HTTP_CONFIG
    esp_err_t secure_err=web_ui_http_config_register(s_server);
    if(secure_err!=ESP_OK) { httpd_stop(s_server); s_server=NULL; return secure_err; }
#endif
    return ESP_OK;
}
