/*************************************************************************
 * Core HTTP helpers (TLS, requests, download)
 ************************************************************************/

#include <string.h>
#include <stdio.h>
#include <ctype.h>
#include <stddef.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_http_client.h"
#include "http_client.h"
#include "http_client_internal.h"

#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif

static char s_base_url[HTTP_CLIENT_BASE_URL_MAX_LEN];
static bool s_inited = false;
static bool s_verify_tls = true;
static esp_http_client_handle_t s_client = NULL; /* persistent keep-alive client */
static GlobalState *s_global_state = NULL;
static SemaphoreHandle_t s_http_lock = NULL;

typedef struct {
    char *buf;
    size_t max;
    size_t used;
} resp_acc_t;
static resp_acc_t s_acc = {0}; /* global accumulator for event handler */

static esp_err_t _http_event_handler(esp_http_client_event_t *evt)
{
    if (!evt) return ESP_FAIL;
    if (evt->event_id == HTTP_EVENT_ON_DATA && evt->data && evt->data_len > 0) {
        resp_acc_t *acc = (resp_acc_t *)evt->user_data;
        if (acc && acc->buf && acc->max) {
            size_t can = evt->data_len <= (acc->max - acc->used - 1) ? evt->data_len : (acc->max - acc->used - 1);
            if (can) { memcpy(acc->buf + acc->used, evt->data, can); acc->used += can; acc->buf[acc->used] = '\0'; }
        }
    }
    return ESP_OK;
}

static void join_url(char *dst, size_t dst_len, const char *base, const char *path)
{
    if (!dst || !dst_len) {
        return;
    }
    dst[0] = '\0';
    if (!base || !*base) {
        snprintf(dst, dst_len, "%s", path ? path : "");
        return;
    }
    if (!path || !*path) {
        snprintf(dst, dst_len, "%s", base);
        return;
    }
    size_t bl = strlen(base);
    bool base_has_slash = (bl > 0 && base[bl - 1] == '/');
    bool path_has_slash = (path[0] == '/');
    if (base_has_slash && path_has_slash) {
        snprintf(dst, dst_len, "%s%s", base, path + 1);
    } else if (!base_has_slash && !path_has_slash) {
        snprintf(dst, dst_len, "%s/%s", base, path);
    } else {
        snprintf(dst, dst_len, "%s%s", base, path);
    }
}

static SemaphoreHandle_t ensure_http_lock(void)
{
    if (!s_http_lock) {
        s_http_lock = xSemaphoreCreateMutex();
    }
    return s_http_lock;
}

static esp_http_client_handle_t ensure_client(const char *url,
                                              int timeout_ms,
                                              bool verify_tls,
                                              const char *pem)
{
    if (s_client) return s_client;

    /* Core HTTP helpers intentionally keep a very small scope:
     * build one client, perform one request, tear it down again.
     * The higher-level session state is owned by http_client_sm. */
    esp_http_client_config_t cfg = {
        .url = url,
        .event_handler = _http_event_handler,
        .user_data = &s_acc,
        .timeout_ms = timeout_ms,
        .crt_bundle_attach = NULL,
        .keep_alive_enable = false,
        .skip_cert_common_name_check = false,
        .addr_type = HTTP_ADDR_TYPE_INET,
        .buffer_size = 1024,
        .buffer_size_tx = 1024
    };
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
    if (verify_tls) {
        cfg.crt_bundle_attach = esp_crt_bundle_attach;
    }
#else
    (void)pem;
#endif
    s_client = esp_http_client_init(&cfg);
    return s_client;
}

static http_result_t do_request_impl(const char *method,
                                     const char *url,
                                     const char *body,
                                     const char *content_type,
                                     char *resp,
                                     size_t max_len,
                                     int timeout_s,
                                     bool verify_tls)
{
    http_result_t R = { .http_code = -1, .err = HTTP_ERROR_INIT };
    if (!s_inited || !url || !*url) return R;

    /* The core helper serializes raw HTTP requests. Higher-level state transitions
     * such as login valid/offline are not decided here. */
    SemaphoreHandle_t lock = ensure_http_lock();
    if (lock) {
        xSemaphoreTake(lock, portMAX_DELAY);
    }

    s_acc = (resp_acc_t){ .buf = resp, .max = max_len, .used = 0 };
    if (resp && max_len) resp[0] = 0;

    int timeout_ms = (timeout_s > 0 ? timeout_s * 1000 : 10000);

    if (verify_tls) {
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        LOG_HTTP_INFO("TLS trust: using CA certificate bundle");
#else
        LOG_HTTP_WARN("TLS trust: NO trust anchor configured (certificate bundle disabled)");
#endif
        LOG_HTTP_INFO("TLS host check: enabled");
    }

    esp_http_client_handle_t client = ensure_client(url, timeout_ms, verify_tls, NULL);
    if (!client) {
        if (lock) xSemaphoreGive(lock);
        return R;
    }

    esp_http_client_set_timeout_ms(client, timeout_ms);
    esp_http_client_set_url(client, url);
    if (method && strcasecmp(method, "POST") == 0) esp_http_client_set_method(client, HTTP_METHOD_POST);
    else if (method && strcasecmp(method, "PUT") == 0) esp_http_client_set_method(client, HTTP_METHOD_PUT);
    else if (method && strcasecmp(method, "DELETE") == 0) esp_http_client_set_method(client, HTTP_METHOD_DELETE);
    else esp_http_client_set_method(client, HTTP_METHOD_GET);
    if (content_type && *content_type) esp_http_client_set_header(client, "Content-Type", content_type);
    if (body && *body) esp_http_client_set_post_field(client, body, strlen(body));

    esp_err_t err = esp_http_client_perform(client);
    if (err != ESP_OK) {
        LOG_HTTP_WARN("perform failed (%s), recreating client", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        s_client = NULL;

        client = ensure_client(url, timeout_ms, verify_tls, NULL);
        if (!client) {
            if (lock) xSemaphoreGive(lock);
            return R;
        }

        esp_http_client_set_timeout_ms(client, timeout_ms);
        esp_http_client_set_url(client, url);
        if (method && strcasecmp(method, "POST") == 0) esp_http_client_set_method(client, HTTP_METHOD_POST);
        else if (method && strcasecmp(method, "PUT") == 0) esp_http_client_set_method(client, HTTP_METHOD_PUT);
        else if (method && strcasecmp(method, "DELETE") == 0) esp_http_client_set_method(client, HTTP_METHOD_DELETE);
        else esp_http_client_set_method(client, HTTP_METHOD_GET);
        if (content_type && *content_type) esp_http_client_set_header(client, "Content-Type", content_type);
        if (body && *body) esp_http_client_set_post_field(client, body, strlen(body));
        err = esp_http_client_perform(client);
    }

    R.http_code = (err == ESP_OK) ? esp_http_client_get_status_code(client) : -1;
    R.err = (err == ESP_OK) ? HTTP_OK : HTTP_ERROR_PERFORM;

    if (client) {
        esp_http_client_cleanup(client);
        s_client = NULL;
    }
    if (lock) {
        xSemaphoreGive(lock);
    }
    return R;
}

/* state-machine hooks */

int  http_client_init_sm(const char *base_url, GlobalState *global_state);
void http_client_stop_sm(void);
void http_client_update_sm_base_url(const char *base_url);
int  http_client_set_sm_short_heart(void);
int  http_client_publish_sm_heart_now(uint32_t wait_ms);

int http_client_init_with_url(const char *base_url, GlobalState *global_state)
{
    if (!base_url || !*base_url || !global_state) return -1;
    s_inited = true;
    s_global_state = global_state;
    snprintf(s_base_url, sizeof(s_base_url), "%s", base_url);
    s_verify_tls = (strncasecmp(base_url, "https", 5) == 0);
    http_client_init_sm(base_url, s_global_state);
    return 0;
}

void http_client_deinit(void){ http_client_stop_sm(); SemaphoreHandle_t lock = ensure_http_lock(); if (lock) xSemaphoreTake(lock, portMAX_DELAY); if (s_client){ esp_http_client_cleanup(s_client); s_client=NULL; } s_inited=false; if (lock) xSemaphoreGive(lock); }

int http_set_base_url(const char *base_url){ if(!base_url||!*base_url) return -1; snprintf(s_base_url,sizeof(s_base_url),"%s",base_url); s_verify_tls = (strncasecmp(base_url,"https",5)==0); http_client_init_sm(base_url, s_global_state); return 0; }

int http_set_task_short_heart(void){ return http_client_set_sm_short_heart(); }

int http_client_publish_heart_now(uint32_t wait_ms){ return http_client_publish_sm_heart_now(wait_ms); }

HTTP_CLIENT_STATUS_E http_client_get_status(void)
{
    if (!s_inited || !s_base_url[0]) {
        return HTTP_CLIENT_STATUS_OFFLINE;
    }

    /* Query returns the state machine's published view, not an inferred result
     * from trying to inspect internal structs under contention. */
    return http_client_get_sm_status();
}

http_result_t http_get_api(const char *api_path, char *resp, size_t max_len, int timeout_s){ char url[256]; join_url(url,sizeof(url),s_base_url,api_path); return do_request_impl("GET",url,NULL,NULL,resp,max_len,timeout_s,s_verify_tls); }

http_result_t http_post_api(const char *api_path, const char *json_body, char *resp, size_t max_len, int timeout_s){ char url[256]; join_url(url,sizeof(url),s_base_url,api_path); return do_request_impl("POST",url,json_body,"application/json",resp,max_len,timeout_s,s_verify_tls); }

http_result_t http_download_api_file(const char *api_path, const char *dest_path, int timeout_s){ char url[256]; join_url(url,sizeof(url),s_base_url,api_path); return http_download_file(url,dest_path,timeout_s); }

http_result_t http_download_file(const char *url, const char *dest_path, int timeout_s)
{
    http_result_t R = { .http_code=-1, .err=HTTP_ERROR_INIT }; if(!s_inited||!url||!*url||!dest_path||!*dest_path) return R;
    FILE *fp = fopen(dest_path,"wb"); if(!fp){ R.err=HTTP_ERROR_PARAM; return R; }
    resp_acc_t acc = {0}; /* unused */
    esp_http_client_config_t cfg = { .url=url, .event_handler=_http_event_handler, .user_data=&acc, .timeout_ms=(timeout_s>0?timeout_s*1000:10000), .crt_bundle_attach=NULL, .skip_cert_common_name_check=false, .addr_type=HTTP_ADDR_TYPE_INET };
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
    if (s_verify_tls) cfg.crt_bundle_attach = esp_crt_bundle_attach;
#endif
    esp_http_client_handle_t client = esp_http_client_init(&cfg); if(!client){ fclose(fp); return R; }
    if (esp_http_client_open(client, 0) == ESP_OK){ char buf[1024]; int rd; while((rd=esp_http_client_read(client,buf,sizeof(buf)))>0){ fwrite(buf,1,rd,fp);} R.http_code=esp_http_client_get_status_code(client); R.err=HTTP_OK; }
    else { R.err=HTTP_ERROR_PERFORM; }
    esp_http_client_close(client); esp_http_client_cleanup(client); fclose(fp); return R;
}

http_result_t http_request_cookie(const char *method, const char *url, const char *body, const char *content_type, const char *cookie_file, char *resp, size_t max_len, int timeout_s)
{ (void)cookie_file; return do_request_impl(method?method:"GET", url, body, content_type, resp, max_len, timeout_s, s_verify_tls); }

void http_client_update_base_url(const char *base_url)
{
    if (!base_url || !*base_url) return;

    SemaphoreHandle_t lock = ensure_http_lock();
    if (lock) xSemaphoreTake(lock, portMAX_DELAY);

    snprintf(s_base_url, sizeof(s_base_url), "%s", base_url);
    s_verify_tls = (strncasecmp(base_url, "https", 5) == 0);
    if (s_client) {
        esp_http_client_cleanup(s_client);
        s_client = NULL;
    }

    if (lock) xSemaphoreGive(lock);
    http_client_update_sm_base_url(base_url);
}
