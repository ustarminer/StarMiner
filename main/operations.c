#include "ota_trust.h"
#include "operations.h"
#include "http_server.h"
#include "nvs.h"
#include "esp_timer.h"
#include "esp_random.h"
#include "esp_ota_ops.h"
#include "esp_log.h"
#include "esp_system.h"
#include "psa/crypto.h"
#include <time.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>

#define COUNT(a) (sizeof(a)/sizeof((a)[0]))
#define LIST(X) X(quiet,1) X(schedule,1) X(start,1439) X(end,1439) X(sleep,1) X(page,3) X(cap,27) X(watchdog,1) X(lock,1) X(efficient,1)
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static OpsSettings settings = {.start=1320,.end=420,.cap=27,.efficient=1};
static AtPoint saved[4];
static atomic_int recall;
static atomic_bool synced, night;
static CandidateStatus candidates;

void ops_candidate(int height, double difficulty)
{
    portENTER_CRITICAL(&mux);
    candidates.count++;
    candidates.height=height;
    candidates.difficulty=difficulty;
    portEXIT_CRITICAL(&mux);
    ops_log("block_found");
}

CandidateStatus ops_candidates(void)
{
    portENTER_CRITICAL(&mux);
    CandidateStatus copy=candidates;
    portEXIT_CRITICAL(&mux);
    return copy;
}
static uint8_t digest[32];
static int64_t deadline;
static bool approved, unavailable;
static uint32_t code;
typedef struct { uint32_t sec; AtPoint p; float efficiency; const char *name; } Entry;
static Entry journal[48];
static unsigned head, used;

static bool valid(OpsSettings s)
{
#define CHECK(k,max) if(s.k > max) return false;
    LIST(CHECK)
#undef CHECK
    return s.cap >= 18 && (!s.schedule || s.start != s.end);
}

OpsSettings ops_get(void)
{
    portENTER_CRITICAL(&mux);
    OpsSettings copy = settings;
    portEXIT_CRITICAL(&mux);
    return copy;
}

static bool persist(const char *name, const void *value, size_t size)
{
    nvs_handle_t h;
    if(nvs_open("operation",NVS_READWRITE,&h)!=ESP_OK) return false;
    bool ok = nvs_set_blob(h,name,value,size)==ESP_OK && nvs_commit(h)==ESP_OK;
    nvs_close(h);
    return ok;
}

void ops_init(void)
{
    candidates.boot=esp_random();
    nvs_handle_t h;
    esp_err_t err=nvs_open("operation",NVS_READWRITE,&h);
    if(err==ESP_OK){
        OpsSettings tmp;
        size_t n=sizeof(tmp);
        err=nvs_get_blob(h,"settings1",&tmp,&n);
        if(err==ESP_OK && n==sizeof(tmp) && valid(tmp)) settings=tmp;
        else if(err!=ESP_ERR_NVS_NOT_FOUND) unavailable=true;
        n=sizeof(saved);
        if(nvs_get_blob(h,"stable1",saved,&n)!=ESP_OK || n!=sizeof(saved)) memset(saved,0,sizeof(saved));
        nvs_close(h);
    } else unavailable=true;
    if(unavailable) settings.lock=1;
    ops_log("boot");
}

void ops_clock_ready(void) { synced=true; }
bool ops_quiet(void) { return night; }

void ops_trial(AtPoint p, float efficiency,const char *name)
{
    Entry e={(uint32_t)(esp_timer_get_time()/1000000),p,efficiency,name};
    portENTER_CRITICAL(&mux);
    journal[head]=e;
    head=(head+1)%COUNT(journal);
    if(used<COUNT(journal)) used++;
    portEXIT_CRITICAL(&mux);
}
void ops_log(const char *name) { ops_trial((AtPoint){0},0,name); }

void ops_save(AtProfile profile,AtPoint p)
{
    if(profile<AT_ECO || profile>AT_PERFORMANCE || !at_point_valid(p)) return;
    AtPoint next[4];
    portENTER_CRITICAL(&mux);
    memcpy(next,saved,sizeof(next));
    portEXIT_CRITICAL(&mux);
    if(next[profile].mhz==p.mhz && next[profile].mv==p.mv) return;
    next[profile]=p;
    if(!persist("stable1",next,sizeof(next))) { ops_log("save_failed"); return; }
    portENTER_CRITICAL(&mux);
    memcpy(saved,next,sizeof(next));
    portEXIT_CRITICAL(&mux);
    ops_trial(p,0,"saved_24h");
}

bool ops_take_saved(AtProfile profile,AtPoint *p)
{
    if(atomic_exchange(&recall,0)!=(int)profile || profile<AT_ECO || profile>AT_PERFORMANCE) return false;
    portENTER_CRITICAL(&mux);
    *p=saved[profile];
    portEXIT_CRITICAL(&mux);
    return at_point_valid(*p) && p->mhz<=at_max_mhz(profile);
}

uint32_t ops_challenge(void)
{
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&mux);
    uint32_t result=(now<deadline && !approved)?code:0;
    portEXIT_CRITICAL(&mux);
    return result;
}

static int64_t visible_since, last_visible;

void ops_prompt(uint32_t token)
{
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&mux);
    if(!token || token!=code || now>=deadline || approved) visible_since=0;
    else {
        if(!visible_since || now-last_visible>1200000) visible_since=now;
        last_visible=now;
    }
    portEXIT_CRITICAL(&mux);
}

bool ops_confirm(void)
{
    int64_t now=esp_timer_get_time();
    portENTER_CRITICAL(&mux);
    bool active=deadline>now && !approved && visible_since && now-visible_since>=2000000 &&
        now-last_visible<1200000;
    if(active) approved=true;
    portEXIT_CRITICAL(&mux);
    if(active) ops_log("physical_confirmation");
    return active;
}

bool ops_authorize(httpd_req_t *req,const cJSON *body)
{
    if(!ops_get().lock && req->method!=HTTP_POST) return true;
    char *payload=body?cJSON_PrintUnformatted(body):NULL;
    if(body && !payload){ httpd_resp_send_500(req); return false; }
    uint8_t hash[32];
    size_t n=0;
    psa_hash_operation_t op=PSA_HASH_OPERATION_INIT;
    bool ok=psa_hash_setup(&op,PSA_ALG_SHA_256)==PSA_SUCCESS &&
        psa_hash_update(&op,(const uint8_t *)&req->method,sizeof(req->method))==PSA_SUCCESS &&
        psa_hash_update(&op,(const uint8_t *)req->uri,strlen(req->uri)+1)==PSA_SUCCESS &&
        (!payload || psa_hash_update(&op,(uint8_t *)payload,strlen(payload))==PSA_SUCCESS) &&
        psa_hash_finish(&op,hash,sizeof(hash),&n)==PSA_SUCCESS && n==sizeof(hash);
    cJSON_free(payload);
    if(!ok){ psa_hash_abort(&op); httpd_resp_send_500(req); return false; }
    int64_t now=esp_timer_get_time();
    uint32_t token=100000+esp_random()%900000;
    portENTER_CRITICAL(&mux);
    if(now>=deadline){
        memcpy(digest,hash,32);
        deadline=now+45000000;
        code=token;
        visible_since=0;
        approved=false;
    }
    bool match=memcmp(digest,hash,32)==0;
    bool allow=approved && match;
    if(allow){ deadline=0; approved=false; }
    token=code;
    portEXIT_CRITICAL(&mux);
    if(!allow){
        char msg[144];
        if(match) snprintf(msg,sizeof(msg),"Check OLED %06lu, hold BOOT for 2 seconds and retry the identical request within 45 seconds.",(unsigned long)token);
        else snprintf(msg,sizeof(msg),"Another physical confirmation is pending. Wait 45 seconds.");
        HTTP_send_json_error(req,"409 Conflict",msg);
    }
    return allow;
}

void ops_tick(GlobalState *g)
{
    static int64_t last, stalled;
    int64_t now=esp_timer_get_time();
    if(now-last<1000000) return;
    last=now;
    OpsSettings s=ops_get();
    time_t t=time(NULL);
    int minute=(int)(t/60%1440);
    night=s.quiet || (s.schedule && synced && (s.start<s.end ? minute>=s.start && minute<s.end : minute>=s.start || minute<s.end));
    SystemModule *sys=&g->SYSTEM_MODULE;
    if(!s.watchdog || !POWER_AUTOTUNE_supported(g) || !g->ASIC_initalized || g->SELF_TEST_MODULE.is_active || sys->mining_paused ||
       sys->pools_unavailable || !sys->is_connected || sys->is_firmware_update || !sys->work_received ||
       sys->hardware_fault || sys->power_fault || sys->overheat_mode) { stalled=0; return; }
    HashrateMonitorModule *hm=&g->HASHRATE_MONITOR_MODULE;
    bool fresh=false;
    if(hm->is_initialized){
        pthread_mutex_lock(&hm->lock);
        uint64_t stamp=hm->total_measurement[0].time_us;
        pthread_mutex_unlock(&hm->lock);
        fresh=stamp && stamp+10000000ULL>(uint64_t)now;
    }
    if(fresh && sys->current_hashrate>0){ stalled=0; return; }
    if(!stalled) stalled=now;
    if(now-stalled>=120000000){
        sys->mining_paused=true;
        ops_log("watchdog_pause");
        stalled=0;
    }
}

static esp_err_t write_ops(httpd_req_t *req,GlobalState *g,cJSON *root)
{
    if(!cJSON_IsObject(root) || !root->child) goto invalid;
    cJSON *load=cJSON_GetObjectItemCaseSensitive(root,"recall");
    if(load){
        if(root->child->next || !cJSON_IsNumber(load) || load->valueint<1 || load->valueint>3 ||
           load->valueint!=load->valuedouble || !POWER_AUTOTUNE_supported(g) || POWER_AUTOTUNE_busy()) goto invalid;
        int idx=load->valueint;
        portENTER_CRITICAL(&mux);
        AtPoint point=saved[idx];
        portEXIT_CRITICAL(&mux);
        if(!at_point_valid(point) || point.mhz>at_max_mhz(idx)) goto invalid;
        recall=idx;
        if(!POWER_AUTOTUNE_request(idx)){ recall=0; goto invalid; }
        return httpd_resp_sendstr(req,"{}");
    }
    OpsSettings next=ops_get();
    cJSON *item;
    cJSON_ArrayForEach(item,root){
        if(!cJSON_IsNumber(item) || item->valuedouble!=item->valueint || item->valueint<0) goto invalid;
#define SET(k,max) if(!strcmp(item->string,#k) && item->valueint<=max){ next.k=item->valueint; continue; }
        LIST(SET)
#undef SET
        goto invalid;
    }
    if(!valid(next) || unavailable) goto invalid;
    if(next.lock!=ops_get().lock && !ops_authorize(req,root)) return ESP_OK;
    if(!persist("settings1",&next,sizeof(next))) return httpd_resp_send_500(req);
    portENTER_CRITICAL(&mux);
    settings=next;
    portEXIT_CRITICAL(&mux);
    ops_log("controls_changed");
    return httpd_resp_sendstr(req,"{}");
invalid:
    return HTTP_send_json_error(req,"400 Bad Request","Invalid settings, unavailable storage or profile.");
}

esp_err_t ops_http(httpd_req_t *req)
{
    httpd_resp_set_type(req,"application/json");
    if(req->method==HTTP_POST){
        if(!req->content_len || req->content_len>512) return httpd_resp_send_err(req,HTTPD_400_BAD_REQUEST,"Bad size");
        char buf[513];
        size_t n=0;
        while(n<req->content_len){
            int r=httpd_req_recv(req,buf+n,req->content_len-n);
            if(r<=0) return ESP_FAIL;
            n+=r;
        }
        buf[n]=0;
        cJSON *body=cJSON_ParseWithOpts(buf,NULL,true);
        esp_err_t ret=write_ops(req,httpd_get_global_user_ctx(req->handle),body);
        cJSON_Delete(body);
        return ret;
    }
    OpsSettings s=ops_get();
    cJSON *root=cJSON_CreateObject();
    if(!root) return httpd_resp_send_500(req);
    cJSON *cfg=cJSON_AddObjectToObject(root,"settings");
#define ADD(k,max) cJSON_AddNumberToObject(cfg,#k,s.k);
    LIST(ADD)
#undef ADD
    cJSON_AddBoolToObject(root,"quietActive",night);
    cJSON_AddBoolToObject(root,"clockReady",synced);
    cJSON_AddBoolToObject(root,"signedUpdates",ota_trust_enabled());
    cJSON_AddNumberToObject(root,"bootId",ops_candidates().boot);
    cJSON_AddNumberToObject(root,"confirmation",ops_challenge());
    cJSON_AddBoolToObject(root,"storageError",unavailable);
    cJSON *history=cJSON_AddArrayToObject(root,"journal");
    cJSON *points=cJSON_AddArrayToObject(root,"saved");
    portENTER_CRITICAL(&mux);
    unsigned start=head,count=used;
    AtPoint copy[4];
    memcpy(copy,saved,sizeof(copy));
    portEXIT_CRITICAL(&mux);
    for(int i=1;i<=3;i++){
        cJSON *row=cJSON_CreateObject();
        cJSON_AddNumberToObject(row,"mhz",copy[i].mhz);
        cJSON_AddNumberToObject(row,"mv",copy[i].mv);
        cJSON_AddItemToArray(points,row);
    }
    for(unsigned i=0;i<count;i++){
        portENTER_CRITICAL(&mux);
        Entry e=journal[(start+COUNT(journal)-1-i)%COUNT(journal)];
        portEXIT_CRITICAL(&mux);
        cJSON *row=cJSON_CreateObject();
        cJSON_AddNumberToObject(row,"second",e.sec);
        cJSON_AddStringToObject(row,"event",e.name);
        cJSON_AddNumberToObject(row,"mhz",e.p.mhz);
        cJSON_AddNumberToObject(row,"mv",e.p.mv);
        cJSON_AddNumberToObject(row,"jth",e.efficiency);
        cJSON_AddItemToArray(history,row);
    }
    char *data=cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    if(!data) return httpd_resp_send_500(req);
    esp_err_t result=httpd_resp_sendstr(req,data);
    cJSON_free(data);
    return result;
}

void ops_boot_check(void *arg)
{
    GlobalState *g=arg;
    const esp_partition_t *running=esp_ota_get_running_partition();
    esp_ota_img_states_t state;
    if(esp_ota_get_state_partition(running,&state)==ESP_OK && state==ESP_OTA_IMG_PENDING_VERIFY){
        for(int i=0;i<90;i++){
            vTaskDelay(pdMS_TO_TICKS(1000));
            if(g->SYSTEM_MODULE.hardware_fault || g->SYSTEM_MODULE.power_fault) break;
            if(i>=29 && g->POWER_MANAGEMENT_MODULE.voltage>0 &&
               (g->ASIC_initalized || !g->SYSTEM_MODULE.is_connected || g->SYSTEM_MODULE.mining_paused ||
                g->SYSTEM_MODULE.pools_unavailable)){
                if(esp_ota_mark_app_valid_cancel_rollback()==ESP_OK) goto done;
                break;
            }
        }
        ESP_LOGE("operations","OTA health check failed");
        esp_ota_mark_app_invalid_rollback_and_reboot();
    }
done:
    vTaskDelete(NULL);
}
