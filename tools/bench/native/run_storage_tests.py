"""Compile the production storage decisions against fault-injecting RAM stubs."""
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[3] / 'components'
security = (ROOT / 'device_security/device_security.c').read_text(encoding='utf8')
wifi = (ROOT / 'wifi_link/wifi_station.c').read_text(encoding='utf8')
web = (ROOT / 'web_ui/web_secure.c').read_text(encoding='utf8')
save_start = web.index('static esp_err_t save(httpd_req_t *r)')
functions = (security[security.index('static const char *const secret_keys'):security.index('esp_err_t device_security_init(void)')]
             + wifi[wifi.index('static bool read_credentials('):wifi.index('static void try_connect(')]
             + wifi[wifi.index('static bool station_write_pending;'):wifi.index('/* Validate candidate')]
             + web[save_start:web.index('\n}',save_start)+2])

stubs = r"""
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
/* Simulate parsed authenticated config objects. No network or real secrets. */
typedef struct node { const char *string,*valuestring; struct node *next,*child; } cJSON;
static cJSON request;
static const cJSON *cJSON_GetObjectItemCaseSensitive(const cJSON *root,const char *key){
    for(cJSON *v=root->child;v;v=v->next)if(!strcmp(v->string,key))return v;
    return NULL;
}
typedef struct { int content_len; } httpd_req_t;
typedef struct { bool supported; } remote_wireguard_status_t;
static bool s_provision_busy,s_test_running,s_reconfiguring;
#define device_security_reset_pending() false
#define NVS_READWRITE 1
#define ESP_ERR_INVALID_ARG 99
#define HTTPD_400_BAD_REQUEST 400
#define HTTPD_500_INTERNAL_SERVER_ERROR 500
#define httpd_resp_send_err(r,e,m) (e)
#define httpd_resp_sendstr(r,s) 200
#define httpd_resp_set_type(r,t) ((void)0)
#define httpd_req_recv(r,b,l) (l)
#define web_auth_require(r) true
#define web_flat_body(b,l) true
#define cJSON_ParseWithOpts(b,o,v) (&request)
#define cJSON_IsString(v) ((v)!=NULL)
#define cJSON_IsObject(v) true
#define clear_bytes(b,n) memset(b,0,n)
#define clear_config_json(v) ((void)0)
#define remote_beast_destination_configured() true
#define remote_beast_reload_policy() ((void)0)
#define remote_wireguard_get_status(p) ((p)->supported=true)
#define is_ipv4(v) true
typedef int nvs_handle_t, esp_err_t;
typedef struct { char record[64]; } account_t;
typedef struct { struct { char ssid[32], password[64]; struct { int authmode; } threshold; } sta; } wifi_config_t;
enum { ESP_OK, ESP_ERR_NVS_NOT_FOUND, ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_SIZE,
       FAULT, ESP_ERR_NVS_REMOVE_FAILED, WIFI_AUTH_OPEN, WIFI_AUTH_WPA2_PSK, NVS_READONLY };
#define ESP_LOGE(...) ((void)0)
#define device_security_ready() true
#define device_security_configured() true
#define esp_fill_random(p,n) memset(p,42,n)
#define nvs_close(n) ((void)0)
static uint8_t vault_key[32];
static int writes, account, key, ssid_read, pass_read;
static const char *orphan;
static char ssid[33]="before", pass[65]="original";
static int nvs_open(const char *name,int flags,int *n){*n=1;return 0;}
static int nvs_get_blob(int n,const char *name,void *data,size_t *len){
    int sz=!strcmp(name,"account")?account:!strcmp(name,"test_key")?key:
           orphan && !strcmp(name,orphan)?31:0;
    if(sz<0)return FAULT;
    *len=sz;
    return sz?0:ESP_ERR_NVS_NOT_FOUND;
}
static int nvs_set_blob(int n,const char *name,void *data,size_t len){writes++;return 0;}
static int nvs_get_str(int n,const char *name,char *s,size_t *len){
    if(!ssid_read)strcpy(s,ssid);
    return ssid_read;
}
/* Every mutation has before/after fault points. Simulate a cold read of
 * durable state at each boundary, including during rollback itself. */
static int point,first,second,observations,defer;
static char pending[65];
static bool pending_password;
static int defer_write(const char *s,bool password){
    if(point!=defer)return 0;
    strcpy(pending,s);
    pending_password=password;
    return ESP_ERR_NVS_REMOVE_FAILED;
}
static void reboot_check(void);
static int fault(void){
    reboot_check();
    point++;
    return point==first || point==second;
}
static int nvs_set_str(int n,const char *name,const char *s){
    writes++;
    if(fault())return FAULT;
    if(defer_write(s,false))return ESP_ERR_NVS_REMOVE_FAILED;
    strcpy(ssid,s);
    ssid_read=0;
    return fault()?FAULT:0;
}
static int nvs_commit(int n){
    if(fault())return FAULT;
    return fault()?FAULT:0;
}
static int device_security_get_secret(const char *name,char *s,size_t size){
    if(!pass_read)strcpy(s,pass);
    return pass_read;
}
static int device_security_set_secret(const char *name,const char *s){
    writes++;
    if(fault())return FAULT;
    if(defer_write(s,true))return ESP_ERR_NVS_REMOVE_FAILED;
    strcpy(pass,s);
    pass_read=0;
    return fault()?FAULT:nvs_commit(1);
}
"""
tests = r"""
static bool prior;
static const char *old_password,*new_password;
static void reboot_check(void){
    wifi_config_t cfg;
    if(!old_password)return; /* vault initialization precedes station trials */
    observations++;
    if(!read_credentials(&cfg))return;
    bool old=prior && !strcmp(cfg.sta.ssid,"before") && !strcmp(cfg.sta.password,old_password);
    bool next=!strcmp(cfg.sta.ssid,"after") && !strcmp(cfg.sta.password,new_password);
    assert(old || next);
    assert(cfg.sta.threshold.authmode==(cfg.sta.password[0]?WIFI_AUTH_WPA2_PSK:WIFI_AUTH_OPEN));
}
static void exercise(int state,int open,int fail,int again){
    ssid_read=(state==0 || state==2)?ESP_ERR_NVS_NOT_FOUND:0;
    pass_read=(state==0 || state==1)?ESP_ERR_NVS_NOT_FOUND:0;
    prior=!ssid_read && !pass_read;
    old_password=state==3?"":"original";
    new_password=open?"":"different";
    strcpy(ssid,"before");strcpy(pass,old_password);
    point=0;first=fail;second=again;
    int rc=persist_station(1,"after",new_password);
    reboot_check();
    wifi_config_t cfg;
    if(defer){
        assert(rc!=0 && station_write_pending && point==defer);
        int before=writes;
        assert(persist_station(1,"retry","retry-pass")==ESP_ERR_INVALID_STATE && writes==before);
        station_write_pending=false; /* reboot resolves the delayed write */
        if(pending_password){strcpy(pass,pending);pass_read=0;}
        else {strcpy(ssid,pending);ssid_read=0;}
        reboot_check();
        defer=0;
    } else if(!fail) {
        assert(!rc && point==12 && read_credentials(&cfg));
        assert(!strcmp(cfg.sta.ssid,"after") && !strcmp(cfg.sta.password,new_password));
    } else {
        assert(rc==FAULT);
        if(prior && !again) {
            assert(read_credentials(&cfg));
            assert(!strcmp(cfg.sta.ssid,"before") && !strcmp(cfg.sta.password,old_password));
        }
        if(!prior && fail>=5 && fail<=8)assert(!read_credentials(&cfg));
    }
}
int main(void){
    account=sizeof(account_t);
    assert(load_vault(1)==ESP_ERR_INVALID_STATE);
    key=31;
    assert(load_vault(1)==ESP_ERR_INVALID_SIZE);
    key=32;
    assert(load_vault(1)==0);
    account=1;
    assert(load_vault(1)==ESP_ERR_INVALID_SIZE);
    account=-1;
    assert(load_vault(1)==FAULT);
    account=0;
    for(unsigned i=0;i<sizeof(secret_keys)/sizeof(secret_keys[0]);i++){
        orphan=secret_keys[i];
        assert(load_vault(1)==ESP_ERR_INVALID_STATE);
    }
    orphan=NULL;key=-1;
    assert(load_vault(1)==FAULT && !writes);
    key=0;
    assert(load_vault(1)==0 && writes==1);
    writes=0;
    wifi_config_t cfg;
    assert(read_credentials(&cfg) && cfg.sta.threshold.authmode==WIFI_AUTH_WPA2_PSK);
    ssid_read=FAULT;
    assert(persist_station(1,"after","new")==FAULT && !writes);
    ssid_read=0;pass_read=FAULT;
    assert(!read_credentials(&cfg) && !cfg.sta.ssid[0]);
    assert(persist_station(1,"after","new")==FAULT && !writes);
    pass_read=ESP_ERR_NVS_NOT_FOUND;
    assert(!read_credentials(&cfg));
    /* Empty store, SSID only, secret only, open and protected. */
    for(int state=0;state<5;state++)for(int open=0;open<2;open++){
        exercise(state,open,0,0);
        for(int operation=1;operation<=9;operation+=4){
            defer=operation;
            exercise(state,open,0,0);
        }
        if(state>=3){
            /* Fail the final publish commit, then defer each rollback write. */
            for(int operation=13;operation<=21;operation+=4){
                defer=operation;
                exercise(state,open,12,0);
            }
        }
        for(int fail=1;fail<=12;fail++){
            exercise(state,open,fail,0);
            for(int again=fail+1;again<=24;again++)exercise(state,open,fail,again);
        }
    }
    first=second=point=0;
    strcpy(ssid,"before");
    strcpy(pass,"original");
    ssid_read=pass_read=0;
    prior=true;
    old_password="original";
    new_password="different";
    httpd_req_t req={1};
    cJSON network={.string="wifi_ssid",.valuestring="after"};
    cJSON secret={.string="wifi_pass",.valuestring="different"};
    int before=writes;
    request.child=&network;
    assert(save(&req)==400 && before==writes);
    request.child=&secret;
    assert(save(&req)==400 && before==writes);
    secret.next=&network;
    s_provision_busy=true;
    assert(save(&req)==500 && before==writes);
    s_provision_busy=false;
    assert(save(&req)==200 && writes==before+3);
    assert(!strcmp(ssid,"after") && !strcmp(pass,"different"));
    printf("%d simulated reboot observations passed\n",observations);
    puts("Vault, station selection, snapshot and rollback checks passed");
}
"""
with tempfile.TemporaryDirectory() as tmp:
    source = Path(tmp) / 'storage.c'
    source.write_text(stubs + functions + tests, encoding='utf8')
    exe = source.with_suffix('.exe')
    subprocess.run(['gcc', '-std=gnu11', '-Wall', '-Werror', '-O2', str(source), '-o', str(exe)], check=True)
    subprocess.run([str(exe)], check=True)
