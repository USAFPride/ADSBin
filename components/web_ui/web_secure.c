/* Local HTTP bench configuration. Credentials only when explicit unsafe
 * Kconfig opt-in is enabled. Never echo passwords in GET or logs. */
#include "sdkconfig.h"
#ifdef CONFIG_ADSBIN_WEB_HTTP_CONFIG
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdbool.h>
#include "esp_http_server.h"
#include "esp_log.h"
#include "nvs.h"
#include "cJSON.h"
#include "web_request.h"
#include "web_ui.h"
#include "web_auth.h"
#include "device_security.h"
#include "wifi_station.h"
#include "remote_beast.h"
#include "remote_wireguard.h"
static const char *TAG="web_secure";
static void clear_bytes(void *p,size_t n) {
    volatile unsigned char *v=p;
    while(n--)*v++=0;
}
static void clear_config_json(cJSON *root) {
    if(root) for(cJSON *v=root->child;v;v=v->next)
        if(cJSON_IsString(v)&&v->valuestring)
            clear_bytes(v->valuestring,strlen(v->valuestring));
    cJSON_Delete(root);
}
static esp_err_t metadata(httpd_req_t *r){
    if(!web_auth_require(r)) return ESP_OK;
    nvs_handle_t n;
    if(nvs_open("web_cfg",NVS_READONLY,&n)!=ESP_OK){
        httpd_resp_set_type(r,"application/json");
        return httpd_resp_sendstr(r,"{\"stored\":false,\"wifi_password_entry_enabled\":true}");
    }
    size_t public_len=0;
    const bool public_saved=nvs_get_str(n,"wg_public",NULL,&public_len)==ESP_OK && public_len==45;
    const char *keys[]={"wifi_ssid","beast_host","beast_port",
                        "wg_endpoint","wg_ip","wg_port","beast_enabled","wg_mgmt_ip","wg_enabled","mlat_fb_port"};
    cJSON *root=cJSON_CreateObject();
    cJSON_AddBoolToObject(root,"stored",true);
    cJSON_AddBoolToObject(root,"wifi_password_entry_enabled",true);
    cJSON_AddBoolToObject(root,"wifi_password_configured",device_security_has_secret("wifi_pass"));
    cJSON_AddBoolToObject(root,"wg_public_configured",public_saved);
    cJSON_AddBoolToObject(root,"wg_private_configured",device_security_has_secret("wg_private"));
    cJSON_AddBoolToObject(root,"wg_psk_configured",device_security_has_secret("wg_psk"));
    cJSON_AddBoolToObject(root,"mlat_fb_token_configured",device_security_has_secret("mlat_fb_token"));
    for(unsigned i=0;i<sizeof(keys)/sizeof(keys[0]);i++){
        size_t size=0;
        if(nvs_get_str(n,keys[i],NULL,&size)==ESP_OK && size>0){
            char *val=calloc(size,1);
            if(val){
                if(nvs_get_str(n,keys[i],val,&size)==ESP_OK)
                    cJSON_AddStringToObject(root,keys[i],val);
                free(val);
            }
        }
    }
    nvs_close(n);
    char *out=cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if(!out)return httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    httpd_resp_set_type(r,"application/json");
    httpd_resp_set_hdr(r,"Cache-Control","no-store");
    esp_err_t result=httpd_resp_sendstr(r,out);
    free(out);
    return result;
}
static bool is_ipv4(const char *s){
    unsigned a,b,c,d;char end;
    return sscanf(s,"%u.%u.%u.%u%c",&a,&b,&c,&d,&end)==4 &&
        a<=255 && b<=255 && c<=255 && d<=255;
}
static esp_err_t save(httpd_req_t *r){
    if(!web_auth_require(r)) return ESP_OK;
    if(r->content_len<=0||r->content_len>1500)
        return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid body length");
    char body[1501]={0};
    int got=0;
    while(got<r->content_len){
        int n=httpd_req_recv(r,body+got,r->content_len-got);
        if(n<=0){clear_bytes(body,sizeof(body));return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Incomplete request");}
        got+=n;
    }
    cJSON *root=web_flat_body(body,got) ? cJSON_ParseWithOpts(body,NULL,true) : NULL;
    clear_bytes(body,sizeof(body));
    if(!root||!cJSON_IsObject(root)){
        clear_config_json(root);
        return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid JSON");
    }
    const char *keys[]={"wifi_ssid","beast_host","beast_port",
                        "wg_public","wg_endpoint","wg_ip","wg_port",
                        "wifi_pass","beast_enabled","wg_private","wg_psk","wg_mgmt_ip","wg_enabled","mlat_fb_port","mlat_fb_token"};
    const size_t limits[]={32,45,5,44,128,15,5,63,1,44,44,15,1,5,64};
    for(const cJSON *item=root->child;item;item=item->next){
        int idx=-1;
        for(unsigned i=0;i<sizeof(keys)/sizeof(keys[0]);i++)if(item->string&&strcmp(item->string,keys[i])==0){idx=(int)i;break;}
        if(idx<0||!cJSON_IsString(item)||!item->valuestring||
           strlen(item->valuestring)>limits[idx]){
            clear_config_json(root);
            return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid field");
        }
        if((idx==8||idx==12) &&
           (strlen(item->valuestring)!=1 ||
            (item->valuestring[0]!='0' && item->valuestring[0]!='1'))) {
            clear_config_json(root);
            return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid enable value");
        }
        if(idx==12 && !strcmp(item->valuestring,"1")) {
            remote_wireguard_status_t vpn;
            remote_wireguard_get_status(&vpn);
            if(!vpn.supported) { clear_config_json(root); return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"VPN build capability disabled"); }
        }
        if(idx==9 || idx==10 || idx==3){
            const char *k=item->valuestring;
            if(strlen(k)!=44 || k[43]!='=' || strspn(k,"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/")!=43){
                clear_config_json(root); return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid WireGuard base64 key");
            }
        }
        if(idx==7){
            size_t pwlen=strlen(item->valuestring);
            if(pwlen<8 || pwlen>63){
                clear_config_json(root);
                return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Test Wi-Fi password must be 8-63 characters");
            }
        }
        if(idx==14 && (strlen(item->valuestring)!=64 || strspn(item->valuestring,"0123456789abcdef")!=64)){
            clear_config_json(root);return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid feedback token");
        }
        if((idx==2||idx==6||idx==13)&&item->valuestring[0]){
            char *end=NULL;long port=strtol(item->valuestring,&end,10);
            if(!end||*end||port<1||port>65535){
                clear_config_json(root);return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid port");
            }
        }
        if((idx==1||idx==5||idx==11)&&item->valuestring[0]&&!is_ipv4(item->valuestring)){
            clear_config_json(root);return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid IPv4 address");
        }
    }
    /* Reject duplicate keys: avoid validation/lookup vs write divergence. */
    for(const cJSON *v=root->child;v;v=v->next)for(const cJSON *q=v->next;q;q=q->next)
        if(!strcmp(v->string,q->string)){clear_config_json(root);return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Duplicate field");}
    const cJSON *ssid=cJSON_GetObjectItemCaseSensitive(root,"wifi_ssid");
    const cJSON *password=cJSON_GetObjectItemCaseSensitive(root,"wifi_pass");
    if((ssid || password) && (!ssid || !password || !ssid->valuestring[0])) {
        clear_config_json(root);
        return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Supply a complete Wi-Fi pair");
    }
    const cJSON *beast_enable=cJSON_GetObjectItemCaseSensitive(root,"beast_enabled");
    if(cJSON_IsString(beast_enable) && !strcmp(beast_enable->valuestring,"1") && !remote_beast_destination_configured()) {
        clear_config_json(root);
        return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Save Beast destination first");
    }
    nvs_handle_t n;
    esp_err_t err=nvs_open("web_cfg",NVS_READWRITE,&n);
    if(err==ESP_OK){
        for(const cJSON *item=root->child;item;item=item->next){
            if(item==ssid || item==password) continue;
            if(!strcmp(item->string,"wg_private") || !strcmp(item->string,"wg_psk") || !strcmp(item->string,"mlat_fb_token"))
                err=device_security_set_secret(item->string,item->valuestring);
            else err=nvs_set_str(n,item->string,item->valuestring);
            if(err!=ESP_OK)break;
        }
        if(err==ESP_OK)err=nvs_commit(n);
        nvs_close(n);
    }
    if(err==ESP_OK && ssid)
        err=wifi_station_save_pair(ssid->valuestring,password->valuestring);
    clear_config_json(root);
    if(err!=ESP_OK)return httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"NVS commit failed");
    remote_beast_reload_policy();
    httpd_resp_set_type(r,"application/json");
    return httpd_resp_sendstr(r,"{\"saved\":true,\"apply\":\"reboot_required\"}");
}
static esp_err_t wifi_test(httpd_req_t *req)
{
    if(!web_auth_require(req)) return ESP_OK;
    esp_err_t err = wifi_station_request_test();
    if (err != ESP_OK)
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                                   "AP+STA not ready or test already running");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"started\":true}");
}

static esp_err_t scan_start(httpd_req_t *r) {
    if(!web_auth_require(r))return ESP_OK;
    if(wifi_station_scan_request()!=ESP_OK)
        {httpd_resp_set_status(r,"409 Conflict");return httpd_resp_sendstr(r,"Wi-Fi operation busy");}
    httpd_resp_set_type(r,"application/json");
    return httpd_resp_sendstr(r,"{\"started\":true}");
}
static esp_err_t scan_results(httpd_req_t *r) {
    if(!web_auth_require(r))return ESP_OK;
    wifi_station_scan_t snapshot={0};
    wifi_station_scan_snapshot(&snapshot);
    cJSON *root=cJSON_CreateObject();
    if(!root)return httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    cJSON_AddBoolToObject(root,"scanning",snapshot.scanning);
    cJSON_AddBoolToObject(root,"complete",snapshot.complete);
    cJSON_AddNumberToObject(root,"error",(double)snapshot.error);
    cJSON *aps=cJSON_AddArrayToObject(root,"networks");
    for(size_t i=0;aps && i<snapshot.count;i++) {
        const wifi_station_ap_t *ap=&snapshot.aps[i];
        cJSON *item=cJSON_CreateObject();
        if(!item)break;
        cJSON_AddStringToObject(item,"ssid",ap->ssid);
        cJSON_AddNumberToObject(item,"rssi",ap->rssi);
        cJSON_AddNumberToObject(item,"authmode",ap->authmode);
        cJSON_AddItemToArray(aps,item);
    }
    char *out=cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if(!out)return httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    httpd_resp_set_type(r,"application/json");
    esp_err_t e=httpd_resp_sendstr(r,out);free(out);return e;
}
static esp_err_t connect_start(httpd_req_t *r) {
    if(!web_auth_require(r))return ESP_OK;
    if(r->content_len<2 || r->content_len>256)
        return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid body");
    char body[257]={0};
    int count=0;
    while(count<r->content_len) {
        int n=httpd_req_recv(r,body+count,r->content_len-count);
        if(n<=0) {clear_bytes(body,sizeof(body));return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Incomplete body");}
        count+=n;
    }
    cJSON *obj=web_flat_body(body,count) ? cJSON_ParseWithOpts(body,NULL,true) : NULL;
    clear_bytes(body,sizeof(body));
    cJSON *ssid=obj?cJSON_GetObjectItemCaseSensitive(obj,"ssid"):NULL;
    cJSON *pass=obj?cJSON_GetObjectItemCaseSensitive(obj,"password"):NULL;
    if(!cJSON_IsString(ssid)||!cJSON_IsString(pass)||!ssid->valuestring||!pass->valuestring||
       !ssid->valuestring[0]||strlen(ssid->valuestring)>32||strlen(pass->valuestring)>63) {
        clear_config_json(obj);
        return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid Wi-Fi credentials");
    }
    esp_err_t e=wifi_station_provision(ssid->valuestring,pass->valuestring);
    clear_config_json(obj);
    if(e==ESP_ERR_INVALID_ARG)return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Invalid password length");
    if(e!=ESP_OK){httpd_resp_set_status(r,"409 Conflict");return httpd_resp_sendstr(r,"Wi-Fi operation busy");}
    httpd_resp_set_type(r,"application/json");
    return httpd_resp_sendstr(r,"{\"started\":true}");
}
static esp_err_t connect_results(httpd_req_t *r) {
    if(!web_auth_require(r))return ESP_OK;
    wifi_station_provision_t status={0};
    wifi_station_provision_snapshot(&status);
    cJSON *root=cJSON_CreateObject();
    if(!root)return httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    cJSON_AddNumberToObject(root,"state",(int)status.state);
    cJSON_AddStringToObject(root,"message",status.message);
    char *out=cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if(!out)return httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"Out of memory");
    httpd_resp_set_type(r,"application/json");
    esp_err_t e=httpd_resp_sendstr(r,out);free(out);return e;
}
esp_err_t web_ui_http_config_register(httpd_handle_t server)
{
    const httpd_uri_t get={.uri="/api/config",.method=HTTP_GET,.handler=metadata};
    const httpd_uri_t post={.uri="/api/config",.method=HTTP_POST,.handler=save};
    esp_err_t err=httpd_register_uri_handler(server,&get);
    if(err==ESP_OK)err=httpd_register_uri_handler(server,&post);
    const httpd_uri_t test={.uri="/api/wifi/test",.method=HTTP_POST,.handler=wifi_test};
    if(err==ESP_OK)err=httpd_register_uri_handler(server,&test);
    const httpd_uri_t scan_post={.uri="/api/wifi/scan",.method=HTTP_POST,.handler=scan_start};
    const httpd_uri_t scan_get={.uri="/api/wifi/scan",.method=HTTP_GET,.handler=scan_results};
    const httpd_uri_t connect_post={.uri="/api/wifi/connect",.method=HTTP_POST,.handler=connect_start};
    const httpd_uri_t connect_get={.uri="/api/wifi/connect",.method=HTTP_GET,.handler=connect_results};
    if(err==ESP_OK)err=httpd_register_uri_handler(server,&scan_post);
    if(err==ESP_OK)err=httpd_register_uri_handler(server,&scan_get);
    if(err==ESP_OK)err=httpd_register_uri_handler(server,&connect_post);
    if(err==ESP_OK)err=httpd_register_uri_handler(server,&connect_get);
    if(err==ESP_OK)ESP_LOGW(TAG,"Local HTTP configuration; reversible development vault, trusted networks only");
    return err;
}
#endif
