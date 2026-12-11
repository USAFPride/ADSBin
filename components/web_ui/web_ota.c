#include "sdkconfig.h"
#include "web_ui.h"
#include "web_auth.h"
#include "device_security.h"
#include "esp_ota_ops.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdbool.h>

#if defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
static const char *TAG="web_ota";
#endif
#if defined(CONFIG_ADSBIN_WEB_SIGNED_OTA) && defined(CONFIG_SECURE_SIGNED_ON_UPDATE) && defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
#define OTA_ENABLED 1
#else
#define OTA_ENABLED 0
#endif
#define TRIAL_US (600LL*1000000LL)
static bool pending_trial(void)
{
    esp_ota_img_states_t state;
    const esp_partition_t *p=esp_ota_get_running_partition();
    return p && esp_ota_get_state_partition(p,&state)==ESP_OK && state==ESP_OTA_IMG_PENDING_VERIFY;
}
/* No automatic acceptance: operator must verify the new receiver through
 * its intended management path. A reset before acceptance rolls back. */
#if defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
static portMUX_TYPE s_trial_lock=portMUX_INITIALIZER_UNLOCKED;
static bool s_trial_expired, s_trial_accepting, s_trial_accepted;
static int64_t s_trial_deadline;
static void trial_task(void *arg)
{
    (void)arg;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        taskENTER_CRITICAL(&s_trial_lock);
        bool accepted=s_trial_accepted;
        bool expired=!accepted && !s_trial_accepting && esp_timer_get_time()>=s_trial_deadline;
        if(expired)s_trial_expired=true;
        taskEXIT_CRITICAL(&s_trial_lock);
        if(accepted)break;
        if(expired) {
            ESP_LOGW(TAG,"OTA trial expired; requesting rollback");
            esp_err_t e=esp_ota_mark_app_invalid_rollback();
            if(e!=ESP_OK) {
                ESP_LOGE(TAG,"Rollback marking failed: %s; physical recovery required",esp_err_to_name(e));
                break;
            }
            if(device_security_request_restart()!=ESP_OK)esp_restart();
            break;
        }
    }
    vTaskDelete(NULL);
}
#endif
void web_ota_trial_start(void)
{
#if defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
    if(!pending_trial())return;
    s_trial_deadline=esp_timer_get_time()+TRIAL_US;
    if(xTaskCreatePinnedToCore(trial_task,"ota_trial",4096,NULL,4,NULL,1)!=pdPASS) {
        ESP_LOGE(TAG,"Cannot start OTA trial timer; restarting unconfirmed image");
        esp_restart();
    }
#endif
}
static esp_err_t ota_status(httpd_req_t *r)
{
    if(!web_auth_require(r))return ESP_OK;
    const esp_partition_t *run=esp_ota_get_running_partition();
    const esp_partition_t *boot=esp_ota_get_boot_partition();
    const esp_partition_t *next=esp_ota_get_next_update_partition(NULL);
    char out[320];
    snprintf(out,sizeof(out),"{\"supported\":%s,\"trial\":%s,\"staged\":%s,\"max_bytes\":%lu,\"running\":\"%s\",\"boot\":\"%s\"}",
        OTA_ENABLED?"true":"false",pending_trial()?"true":"false",
        run&&boot&&run->address!=boot->address?"true":"false",
        (unsigned long)(next?next->size:0),run?run->label:"",boot?boot->label:"");
    httpd_resp_set_type(r,"application/json");
    return httpd_resp_sendstr(r,out);
}
#if OTA_ENABLED
static esp_err_t upload(httpd_req_t *r)
{
    if(!web_auth_require_upload(r))return ESP_OK;
    const esp_partition_t *run=esp_ota_get_running_partition();
    const esp_partition_t *boot=esp_ota_get_boot_partition();
    const esp_partition_t *next=esp_ota_get_next_update_partition(NULL);
    esp_ota_img_states_t state;
    if(!run||!boot||!next||run->address!=boot->address||run->address==next->address||
       esp_ota_get_state_partition(run,&state)!=ESP_OK||state!=ESP_OTA_IMG_VALID)
        return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Require confirmed running slot and no staged update");
    if(r->content_len<sizeof(esp_app_desc_t)+64 || r->content_len>next->size)
        return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Image size outside inactive slot");
    unsigned char *buf=malloc(4096);
    if(!buf)return httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"No upload buffer");
    esp_ota_handle_t handle=0;
    esp_err_t e=esp_ota_begin(next,OTA_WITH_SEQUENTIAL_WRITES,&handle);
    bool opened=e==ESP_OK;
    size_t total=0;
    int64_t deadline=esp_timer_get_time()+120LL*1000000LL;
    while(e==ESP_OK && total<r->content_len) {
        if(device_security_reset_pending()||esp_timer_get_time()>deadline){e=ESP_ERR_TIMEOUT;break;}
        size_t n=r->content_len-total;
        if(n>4096)n=4096;
        int got=httpd_req_recv(r,(char*)buf,n);
        if(got<=0){e=ESP_FAIL;break;}
        e=esp_ota_write(handle,buf,(size_t)got);
        total+=(size_t)got;
        vTaskDelay(1);
    }
    free(buf);
    if(e==ESP_OK) {
        e=esp_ota_end(handle); /* includes configured signature verification */
        opened=false;
    }
    if(opened)esp_ota_abort(handle);
    if(e==ESP_OK) {
        esp_app_desc_t desc;
        e=esp_ota_get_partition_description(next,&desc);
        if(e==ESP_OK && strncmp(desc.project_name,esp_app_get_description()->project_name,sizeof(desc.project_name)))
            e=ESP_ERR_INVALID_ARG;
    }
    if(e==ESP_OK && !device_security_reset_pending())e=esp_ota_set_boot_partition(next);
    else if(e==ESP_OK)e=ESP_ERR_INVALID_STATE;
    if(e!=ESP_OK) {
        ESP_LOGW(TAG,"OTA rejected: %s",esp_err_to_name(e));
        return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Firmware upload or verification failed; reboot not requested");
    }
    httpd_resp_set_type(r,"application/json");
    return httpd_resp_sendstr(r,"{\"staged\":true,\"reboot_required\":true}");
}
#endif
#if defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
static esp_err_t confirm_trial(httpd_req_t *r)
{
    if(!web_auth_require(r))return ESP_OK;
    char body[32]={0};
    const char expected[]="{\"confirm\":true}";
    if(r->content_len!=sizeof(expected)-1)return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Confirmation required");
    size_t count=0;
    while(count<r->content_len){
        int n=httpd_req_recv(r,body+count,r->content_len-count);
        if(n<=0)return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Incomplete confirmation");
        count+=(size_t)n;
    }
    if(strcmp(body,expected)||!pending_trial())return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"No pending trial or invalid confirmation");
    taskENTER_CRITICAL(&s_trial_lock);
    bool allowed=!s_trial_expired&&!s_trial_accepting&&!s_trial_accepted&&s_trial_deadline>esp_timer_get_time();
    if(allowed)s_trial_accepting=true;
    taskEXIT_CRITICAL(&s_trial_lock);
    if(!allowed)return httpd_resp_send_err(r,HTTPD_400_BAD_REQUEST,"Trial expired or busy");
    esp_err_t e=esp_ota_mark_app_valid_cancel_rollback();
    taskENTER_CRITICAL(&s_trial_lock);
    s_trial_accepting=false;
    s_trial_accepted=e==ESP_OK;
    taskEXIT_CRITICAL(&s_trial_lock);
    if(e!=ESP_OK)return httpd_resp_send_err(r,HTTPD_500_INTERNAL_SERVER_ERROR,"Trial confirmation failed");
    httpd_resp_set_type(r,"application/json");
    return httpd_resp_sendstr(r,"{\"confirmed\":true}");
}
#endif
esp_err_t web_ota_register(httpd_handle_t server)
{
    const httpd_uri_t status={.uri="/api/system/ota",.method=HTTP_GET,.handler=ota_status};
    esp_err_t e=httpd_register_uri_handler(server,&status);
#if OTA_ENABLED
    const httpd_uri_t write={.uri="/api/system/ota",.method=HTTP_POST,.handler=upload};
    if(e==ESP_OK)e=httpd_register_uri_handler(server,&write);
#endif
#if defined(CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE)
    const httpd_uri_t confirm={.uri="/api/system/ota/confirm",.method=HTTP_POST,.handler=confirm_trial};
    if(e==ESP_OK)e=httpd_register_uri_handler(server,&confirm);
#endif
    return e;
}
