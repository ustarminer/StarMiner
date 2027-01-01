/*************************************************************************
 * HTTP state machine
 *
 * Ownership model:
 * - http_client_sm owns the top-level device lifecycle:
 *     network ready -> HTTP login/register -> MQTT running
 * - mqtt_client owns connection/session details and publishes a simple
 *   liveness verdict (`mqtt_client_is_alive()` / `mqtt_client_get_status()`).
 * - Heart publishing intentionally stays here instead of moving into
 *   mqtt_client so we do not introduce another periodic task/timer.
 *
 * Recovery model:
 * - Network loss tears both HTTP and MQTT down.
 * - Login success rebuilds MQTT from the newly received config.
 * - If MQTT stays non-alive for too long, HTTP is also marked offline
 *   so the state machine goes back through login instead of trying to
 *   stack multiple partial recovery paths.
 ************************************************************************/

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include "esp_heap_caps.h"
#include "mbedtls/x509_crt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_timer.h"
#include "cJSON.h"
#include "nvs_config.h"
#include "connect.h"
#include "errcode.h"
#include "http_client.h"
#include "http_client_internal.h"
#include "mqtt/mqtt_client.h"
#include "network_monitor.h"
#include "upgrade/upgrade_manager.h"

/* forward decls to avoid implicit declaration warnings */
void http_client_stop_sm(void);

static http_sm_ctx_t *g_ctx = NULL; /* heap-allocated context */
static TaskHandle_t g_task = NULL;
static SemaphoreHandle_t g_lock = NULL;
static volatile HTTP_CLIENT_STATUS_E g_http_status = HTTP_CLIENT_STATUS_OFFLINE;
static uint64_t g_last_wifi_wait_log_ms = 0;
static uint64_t g_last_clock_wait_log_ms = 0;
static uint64_t g_last_heap_diag_log_ms = 0;

#define HTTP_HEAP_DIAG_INTERVAL_MS 60000ULL

typedef struct {
    uint64_t now;
    bool net_ok;
    bool net_stable;
    bool time_ok;
    /* Snapshot of the latest MQTT connection state for the current loop. */
    mqtt_status_e mqtt_st;
    bool mqtt_alive;
    uint64_t mqtt_last_rx_ms;
} http_sm_runtime_t;

static uint64_t now_ms(void){ return (uint64_t)(esp_timer_get_time()/1000ULL); }

static void mqtt_server_clear_ca_cert(mqtt_server_t *mqtt_s);

static void http_sm_log_heap_diag(http_sm_ctx_t *ctx, const http_sm_runtime_t *rt, const char *stage)
{
    uint64_t now = rt ? rt->now : now_ms();

    if (g_last_heap_diag_log_ms > 0 &&
        now >= g_last_heap_diag_log_ms &&
        (now - g_last_heap_diag_log_ms) < HTTP_HEAP_DIAG_INTERVAL_MS) {
        return;
    }
    g_last_heap_diag_log_ms = now;

    LOG_HTTP_INFO("heap diag stage=%s uptime_ms=%llu http=%d login=%d mqtt_ready=%d mqtt_st=%d mqtt_alive=%d "
                  "free_heap=%u free_8bit=%u min_8bit=%u largest_8bit=%u "
                  "free_internal=%u min_internal=%u largest_internal=%u "
                  "free_spiram=%u min_spiram=%u largest_spiram=%u",
                  stage ? stage : "",
                  (unsigned long long)now,
                  (int)g_http_status,
                  (ctx && ctx->http_login_valid) ? 1 : 0,
                  (ctx && ctx->mqtt_config_ready) ? 1 : 0,
                  rt ? (int)rt->mqtt_st : -1,
                  (rt && rt->mqtt_alive) ? 1 : 0,
                  (unsigned int)esp_get_free_heap_size(),
                  (unsigned int)heap_caps_get_free_size(MALLOC_CAP_8BIT),
                  (unsigned int)heap_caps_get_minimum_free_size(MALLOC_CAP_8BIT),
                  (unsigned int)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
                  (unsigned int)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                  (unsigned int)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                  (unsigned int)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                  (unsigned int)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
                  (unsigned int)heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT),
                  (unsigned int)heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

static uint64_t elapsed_ms(uint64_t now, uint64_t since)
{
    return (now >= since) ? (now - since) : 0;
}

static bool http_sm_lock(TickType_t timeout_ticks)
{
    return g_lock && xSemaphoreTake(g_lock, timeout_ticks) == pdTRUE;
}

static void http_sm_unlock(void)
{
    if (g_lock) {
        xSemaphoreGive(g_lock);
    }
}

static void http_sm_set_status(HTTP_CLIENT_STATUS_E status)
{
    g_http_status = status;
}

static void http_sm_reset_mqtt_runtime(http_sm_ctx_t *ctx)
{
    if (!ctx) {
        return;
    }

    /* HTTP only remembers when MQTT was last considered healthy.
     * Detailed connection/session state stays inside mqtt_client. */
    ctx->last_mqtt_healthy_ms = 0;
}

static void http_sm_clear_http_failure_window(http_sm_ctx_t *ctx)
{
    if (ctx) {
        ctx->first_http_login_failure_ms = 0;
        ctx->consecutive_http_failures = 0;
    }
}

static void http_sm_note_http_login_failure(http_sm_ctx_t *ctx, uint64_t now)
{
    if (!ctx) {
        return;
    }
    if (ctx->first_http_login_failure_ms == 0) {
        ctx->first_http_login_failure_ms = now;
    }
}

static void http_sm_mark_http_offline(http_sm_ctx_t *ctx, const char *reason)
{
    if (!ctx) {
        return;
    }

    /* This is the single "fall back to login" path. Whenever HTTP becomes
     * invalid we also throw away the current MQTT session/config snapshot,
     * so the next recovery always starts from a clean login. */
    LOG_HTTP_WARN("http offline: %s", reason ? reason : "unspecified");
    mqtt_client_deinit();
    mqtt_server_clear_ca_cert(&ctx->mqtt_s);
    memset(&ctx->mqtt_s, 0, sizeof(ctx->mqtt_s));
    http_sm_set_status(HTTP_CLIENT_STATUS_OFFLINE);
    ctx->http_login_valid = false;
    ctx->mqtt_config_ready = false;
    ctx->http_request_inflight = false;
    ctx->short_heart_window_enabled = false;
    ctx->last_http_login_attempt_ms = 0;
    http_sm_reset_mqtt_runtime(ctx);
}

static void http_sm_record_http_result(http_sm_ctx_t *ctx,
                                       const char *operation,
                                       uint64_t req_start_ms,
                                       http_result_t result)
{
    uint64_t now = now_ms();
    if (!ctx) {
        return;
    }
    snprintf(ctx->last_http_operation, sizeof(ctx->last_http_operation), "%s", operation ? operation : "");
    if (operation && (strcmp(operation, "login") == 0 || strcmp(operation, "register") == 0)) {
        ctx->last_http_login_ms = now;
    } else if (operation && strcmp(operation, "update") == 0) {
        ctx->last_http_update_ms = now;
    }
    ctx->last_http_code = result.http_code;
    ctx->last_http_err = (int)result.err;
    ctx->last_http_elapsed_ms = (req_start_ms > 0 && now >= req_start_ms) ? (uint32_t)(now - req_start_ms) : 0;
    if (result.err == HTTP_OK && result.http_code == 200) {
        ctx->consecutive_http_failures = 0;
    } else {
        ctx->consecutive_http_failures++;
    }
}

static void http_sm_handle_network_loss(http_sm_ctx_t *ctx)
{
    if (!ctx || ctx->network_loss_handled) {
        return;
    }

    LOG_HTTP_WARN("wifi not ready, pause http/mqtt activity");
    http_sm_mark_http_offline(ctx, "network offline");
    http_sm_clear_http_failure_window(ctx);
    network_monitor_reset_dns_probe();
    ctx->net_ready_since_ms = 0;
    ctx->network_loss_handled = true;
}

static bool network_ready(const http_sm_ctx_t *ctx)
{
    if (!ctx || !ctx->global_state) {
        return false;
    }
    const SystemModule *module = &ctx->global_state->SYSTEM_MODULE;
    return module->is_connected && module->ip_addr_str[0] != '\0';
}

static bool clock_ready(const http_sm_ctx_t *ctx)
{
    if (!ctx || !ctx->global_state) {
        return false;
    }
    return ctx->global_state->SYSTEM_MODULE.lastClockSync > 0;
}

static bool is_upgrade_short_heart(const http_sm_ctx_t *ctx)
{
    if (!ctx || !ctx->global_state) {
        return false;
    }
    const SystemModule *module = &ctx->global_state->SYSTEM_MODULE;
    if (module->is_firmware_update) {
        return true;
    }
    if (strcmp(module->upgrade_status, "downloading") == 0 ||
        strcmp(module->upgrade_status, "checking") == 0 ||
        strcmp(module->upgrade_status, "cooling") == 0) {
        return true;
    }
    return false;
}

static void copy_topic_list(cJSON *arr,
                            char dst[8][MQTT_TOPIC_MAX_LEN],
                            uint8_t *dst_count)
{
    *dst_count = 0;
    if (!cJSON_IsArray(arr)) {
        return;
    }
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        cJSON *tp = cJSON_GetObjectItem(it, "topic");
        if (!cJSON_IsString(tp) || !tp->valuestring || tp->valuestring[0] == '\0') {
            continue;
        }
        if (*dst_count >= 8) {
            break;
        }
        snprintf(dst[*dst_count], MQTT_TOPIC_MAX_LEN, "%s", tp->valuestring);
        (*dst_count)++;
    }
}

static void mqtt_server_clear_ca_cert(mqtt_server_t *mqtt_s)
{
    if (!mqtt_s) {
        return;
    }
    if (mqtt_s->ca_cert_pem) {
        free(mqtt_s->ca_cert_pem);
        mqtt_s->ca_cert_pem = NULL;
    }
    mqtt_s->ca_cert_pem_len = 0;
}

static bool mqtt_ca_cert_pem_valid(const char *pem, size_t len)
{
    if (!pem ||
        len == 0 ||
        len > MQTT_CA_CERT_MAX_LEN ||
        !strstr(pem, "-----BEGIN CERTIFICATE-----") ||
        !strstr(pem, "-----END CERTIFICATE-----")) {
        return false;
    }

    mbedtls_x509_crt cert;
    mbedtls_x509_crt_init(&cert);
    int rc = mbedtls_x509_crt_parse(&cert, (const unsigned char *)pem, len + 1);
    mbedtls_x509_crt_free(&cert);
    return rc == 0;
}

static void parse_mqtt_ca_cert(mqtt_server_t *mqtt_s, const cJSON *obj)
{
    const cJSON *cert = cJSON_GetObjectItem(obj, "mqtt_ca_cert");
    if (!cert) {
        return;
    }
    if (!cJSON_IsString(cert) || !cert->valuestring || cert->valuestring[0] == '\0') {
        LOG_HTTP_WARN("mqtt_ca_cert ignored: empty or non-string, fallback to CA bundle");
        return;
    }

    size_t len = strlen(cert->valuestring);
    if (!mqtt_ca_cert_pem_valid(cert->valuestring, len)) {
        LOG_HTTP_WARN("mqtt_ca_cert ignored: invalid PEM or too large len=%u max=%u",
                      (unsigned int)len,
                      (unsigned int)MQTT_CA_CERT_MAX_LEN);
        return;
    }

    mqtt_s->ca_cert_pem = (char *)heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!mqtt_s->ca_cert_pem) {
        LOG_HTTP_WARN("mqtt_ca_cert ignored: alloc failed len=%u", (unsigned int)len);
        return;
    }
    memcpy(mqtt_s->ca_cert_pem, cert->valuestring, len + 1);
    mqtt_s->ca_cert_pem_len = len;
    LOG_HTTP_INFO("mqtt_ca_cert accepted len=%u", (unsigned int)len);
}

static bool parse_login_response(http_sm_ctx_t *ctx, cJSON *obj, bool need_register)
{
    int code_ok = 0;
    cJSON *v = cJSON_GetObjectItem(obj, "code");
    if (cJSON_IsNumber(v) && v->valueint == 0) {
        code_ok = 1;
    }
    if (!code_ok) {
        LOG_HTTP_ERROR("%s failed: code=%d",
                       need_register ? "register" : "login",
                       (cJSON_IsNumber(v) ? v->valueint : -1));
        return false;
    }

    /* Every successful login replaces the previous MQTT config entirely.
     * We do not merge old/new topic lists because that tends to preserve
     * stale routing when server-side config changes. */
    mqtt_server_clear_ca_cert(&ctx->mqtt_s);
    memset(&ctx->mqtt_s, 0, sizeof(ctx->mqtt_s));
    ctx->mqtt_config_ready = false;
    /* Align with h616 behavior: default enable MQTT heart publish unless server explicitly disables it. */
    ctx->mqtt_heart_flag = true;

    const cJSON *ms_ip = cJSON_GetObjectItem(obj, "mqtt_server_ip");
    const cJSON *ms_port = cJSON_GetObjectItem(obj, "mqtt_server_port");
    const cJSON *start_work = cJSON_GetObjectItem(obj, "start_working");
    const cJSON *mqtt_heart = cJSON_GetObjectItem(obj, "mqtt_heart_flag");
    const cJSON *ms_user = cJSON_GetObjectItem(obj, "mqtt_user_name");
    const cJSON *ms_passwd = cJSON_GetObjectItem(obj, "mqtt_user_passwd");

    if (cJSON_IsString(ms_ip) && ms_ip->valuestring) {
        snprintf(ctx->mqtt_s.ip, sizeof(ctx->mqtt_s.ip), "%s", ms_ip->valuestring);
    }
    if (cJSON_IsNumber(ms_port)) {
        ctx->mqtt_s.port = (uint16_t)ms_port->valueint;
    }
    if (cJSON_IsString(ms_user) && ms_user->valuestring) {
        snprintf(ctx->mqtt_s.user, sizeof(ctx->mqtt_s.user), "%s", ms_user->valuestring);
    }
    if (cJSON_IsString(ms_passwd) && ms_passwd->valuestring) {
        snprintf(ctx->mqtt_s.passwd, sizeof(ctx->mqtt_s.passwd), "%s", ms_passwd->valuestring);
    }
    if (cJSON_IsBool(mqtt_heart)) {
        ctx->mqtt_heart_flag = cJSON_IsTrue(mqtt_heart);
    }
    parse_mqtt_ca_cert(&ctx->mqtt_s, obj);

    copy_topic_list(cJSON_GetObjectItem(obj, "sub"), ctx->mqtt_s.sub_topic, &ctx->mqtt_s.sub_topic_num);
    copy_topic_list(cJSON_GetObjectItem(obj, "pub"), ctx->mqtt_s.pub_topic, &ctx->mqtt_s.pub_topic_num);

    ctx->mqtt_config_ready =
        (ctx->mqtt_s.ip[0] != '\0' && ctx->mqtt_s.port > 0 &&
         (ctx->mqtt_s.pub_topic_num > 0 || ctx->mqtt_s.sub_topic_num > 0));
    if (!ctx->mqtt_config_ready) {
        mqtt_server_clear_ca_cert(&ctx->mqtt_s);
    }

    LOG_HTTP_INFO("LOGIN OK: code=%d start=%s sub=%d pub=%d mqtt_heart=%d",
                  code_ok,
                  (cJSON_IsBool(start_work) ? (cJSON_IsTrue(start_work) ? "true" : "false") : ""),
                  ctx->mqtt_s.sub_topic_num,
                  ctx->mqtt_s.pub_topic_num,
                  ctx->mqtt_heart_flag ? 1 : 0);

    return true;
}

static void apply_mqtt_connection(http_sm_ctx_t *ctx)
{
    if (!ctx->mqtt_config_ready) {
        /* If login did not provide valid MQTT config, keep MQTT fully down
         * instead of carrying a half-configured previous session forward. */
        mqtt_client_deinit();
        return;
    }
    if (mqtt_client_get_status() != MQTT_STATUS_OFFLINE) {
        /* mqtt_client is the source of truth for connection state. We only
         * create a new client when it explicitly says the session is offline. */
        return;
    }

    const char *pub[8] = {0};
    const char *sub[8] = {0};
    for (uint8_t i = 0; i < ctx->mqtt_s.pub_topic_num; i++) {
        pub[i] = ctx->mqtt_s.pub_topic[i];
    }
    for (uint8_t i = 0; i < ctx->mqtt_s.sub_topic_num; i++) {
        sub[i] = ctx->mqtt_s.sub_topic[i];
    }

    if (mqtt_client_init(ctx->mqtt_s.ip,
                         ctx->mqtt_s.port,
                         ctx->mqtt_s.user,
                         ctx->mqtt_s.passwd,
                         pub,
                         ctx->mqtt_s.pub_topic_num,
                         sub,
                         ctx->mqtt_s.sub_topic_num,
                         ctx->mqtt_s.ca_cert_pem) != 0) {
        LOG_HTTP_WARN("MQTT init failed");
    }
}

static void rebuild_mqtt_connection(http_sm_ctx_t *ctx)
{
    if (!ctx) {
        return;
    }

    /* Login success always forces a clean MQTT rebuild. This avoids the
     * old problem where HTTP had already refreshed config while MQTT was
     * still stuck in a previous reconnect attempt. */
    mqtt_client_deinit();
    http_sm_reset_mqtt_runtime(ctx);
    apply_mqtt_connection(ctx);
}

static void http_sm_refresh_network_state(http_sm_ctx_t *ctx, http_sm_runtime_t *rt)
{
    rt->net_ok = network_ready(ctx);
    if (rt->net_ok) {
        if (ctx->network_loss_handled) {
            LOG_HTTP_INFO("wifi recovered, http/mqtt state machine resumed");
            ctx->network_loss_handled = false;
        }
        if (ctx->net_ready_since_ms == 0) {
            ctx->net_ready_since_ms = rt->now;
            LOG_HTTP_INFO("wifi ready detected, waiting %u ms before http requests", (unsigned)WIFI_READY_STABLE_MS);
        }
    } else {
        ctx->net_ready_since_ms = 0;
    }

    /* Wi-Fi "connected" is not enough on its own; we wait a short stable
     * window so HTTP does not start during DHCP / route churn. */
    rt->net_stable = rt->net_ok &&
                     ctx->net_ready_since_ms > 0 &&
                     (elapsed_ms(rt->now, ctx->net_ready_since_ms) >= WIFI_READY_STABLE_MS);
}

static void http_sm_refresh_mqtt_state(http_sm_ctx_t *ctx, http_sm_runtime_t *rt)
{
    rt->mqtt_st = mqtt_client_get_status();
    rt->mqtt_alive = mqtt_client_is_alive();
    rt->mqtt_last_rx_ms = mqtt_client_get_last_rx_ms();

    if (rt->mqtt_alive) {
        /* HTTP does not infer MQTT health itself. It just remembers the last
         * time mqtt_client said the session was alive. */
        ctx->last_mqtt_healthy_ms = rt->now;
    }
}

static bool http_sm_mqtt_unusable(const http_sm_runtime_t *rt)
{
    return !rt->mqtt_alive || rt->mqtt_st != MQTT_STATUS_ONLINE;
}

static bool http_sm_pool_unusable(const http_sm_ctx_t *ctx, uint64_t now)
{
    if (!ctx || !ctx->global_state) {
        return false;
    }

    const SystemModule *module = &ctx->global_state->SYSTEM_MODULE;
    if (module->sleep_mode_active) {
        return false;
    }

    bool pool_error_seen = module->last_pool_error_ms > 0;
    bool pool_rx_stale = module->last_pool_rx_ms == 0 ||
                         elapsed_ms(now, module->last_pool_rx_ms) >= HTTP_FAKE_ONLINE_FAILURE_MS;
    return !module->pool_connected && pool_error_seen && pool_rx_stale;
}

static bool http_sm_prepare_fake_online_recovery(http_sm_ctx_t *ctx, const http_sm_runtime_t *rt)
{
    if (!ctx || !rt) {
        return false;
    }
    if (ctx->http_request_inflight ||
        !rt->net_ok ||
        ctx->http_login_valid ||
        ctx->first_http_login_failure_ms == 0 ||
        elapsed_ms(rt->now, ctx->first_http_login_failure_ms) < HTTP_FAKE_ONLINE_FAILURE_MS ||
        !http_sm_mqtt_unusable(rt) ||
        !http_sm_pool_unusable(ctx, rt->now) ||
        !network_monitor_dns_failed_for(rt->now, HTTP_FAKE_ONLINE_FAILURE_MS)) {
        return false;
    }
    if (ctx->last_wifi_reinit_ms > 0 &&
        elapsed_ms(rt->now, ctx->last_wifi_reinit_ms) < WIFI_REINIT_COOLDOWN_MS) {
        return false;
    }

    uint64_t fail_ms = elapsed_ms(rt->now, ctx->first_http_login_failure_ms);
    uint64_t cooldown_ms = (ctx->last_wifi_reinit_ms > 0) ? elapsed_ms(rt->now, ctx->last_wifi_reinit_ms) : 0;
    const SystemModule *module = &ctx->global_state->SYSTEM_MODULE;
    LOG_HTTP_WARN("fake online suspected: http_fail=%llums mqtt_st=%d mqtt_alive=%d pool_conn=%d pool_rx_age=%llums dns_fail=%llums cooldown=%llums",
                  (unsigned long long)fail_ms,
                  (int)rt->mqtt_st,
                  rt->mqtt_alive ? 1 : 0,
                  module->pool_connected ? 1 : 0,
                  (unsigned long long)elapsed_ms(rt->now, module->last_pool_rx_ms),
                  (unsigned long long)network_monitor_dns_failure_ms(rt->now),
                  (unsigned long long)cooldown_ms);

    ctx->last_wifi_reinit_ms = rt->now;
    http_sm_clear_http_failure_window(ctx);
    http_sm_mark_http_offline(ctx, "fake online recovery");
    return true;
}

static void http_sm_run_wifi_reinit(http_sm_ctx_t *ctx)
{
    if (!ctx || !ctx->global_state) {
        return;
    }

    char *ssid = nvs_config_get_string(NVS_CONFIG_WIFI_SSID);
    char *pass = nvs_config_get_string(NVS_CONFIG_WIFI_PASS);
    if (!ssid || ssid[0] == '\0') {
        LOG_HTTP_WARN("fake online recovery skipped: empty wifi ssid");
        if (ssid) {
            free(ssid);
        }
        if (pass) {
            free(pass);
        }
        return;
    }

    esp_err_t ret = wifi_reinit_sta(ctx->global_state, ssid, pass ? pass : "");
    LOG_HTTP_WARN("fake online recovery: wifi_reinit_sta returned %s", esp_err_to_name(ret));

    free(ssid);
    if (pass) {
        free(pass);
    }
}

static bool http_sm_should_run_login(const http_sm_ctx_t *ctx, const http_sm_runtime_t *rt)
{
    return !ctx->http_request_inflight &&
           rt->net_stable &&
           rt->time_ok &&
           (!ctx->http_login_valid && (elapsed_ms(rt->now, ctx->last_http_login_attempt_ms) > LOGIN_RETRY_MS));
}

static void http_sm_log_login_wait(const http_sm_ctx_t *ctx, const http_sm_runtime_t *rt)
{
    if (!rt->net_ok && (elapsed_ms(rt->now, ctx->last_http_login_attempt_ms) > LOGIN_RETRY_MS)) {
        LOG_HTTP_DEBUG("skip login: wifi not ready");
        return;
    }

    if (rt->net_stable && !rt->time_ok && elapsed_ms(rt->now, g_last_clock_wait_log_ms) > 1000) {
        g_last_clock_wait_log_ms = rt->now;
        LOG_HTTP_INFO("skip http request: waiting clock sync");
        return;
    }

    if (rt->net_ok && !rt->net_stable && elapsed_ms(rt->now, g_last_wifi_wait_log_ms) > 1000) {
        g_last_wifi_wait_log_ms = rt->now;
        uint64_t waited = (ctx->net_ready_since_ms > 0) ? elapsed_ms(rt->now, ctx->net_ready_since_ms) : 0;
        LOG_HTTP_INFO("skip http request: wifi settling %llums/%ums",
                      (unsigned long long)waited, (unsigned)WIFI_READY_STABLE_MS);
    }
}

static void http_sm_handle_login(http_sm_ctx_t *ctx, const http_sm_runtime_t *rt)
{
    bool need_register = !nvs_config_get_bool(NVS_CONFIG_HTTP_SERVER_REGISTER);
    const char *path = need_register ? "/api/v1/device/register" : "/api/v1/device/login";
    bool resp_from_ctx = false;
    char *body = NULL;
    char *resp = NULL;

    if (!http_sm_lock(portMAX_DELAY)) {
        return;
    }

    if (!http_sm_should_run_login(ctx, rt)) {
        http_sm_log_login_wait(ctx, rt);
        if (!rt->net_ok && (elapsed_ms(rt->now, ctx->last_http_login_attempt_ms) > LOGIN_RETRY_MS)) {
            ctx->last_http_login_attempt_ms = rt->now;
        }
        http_sm_unlock();
        return;
    }

    /* Login/register is the only place where HTTP transitions from offline
     * back to alive. Every other part of the state machine depends on this
     * becoming valid first. */
    ctx->http_request_inflight = true;
    resp_from_ctx = (ctx->recv_buf != NULL);
    resp = resp_from_ctx ? ctx->recv_buf : (char *)heap_caps_malloc(HTTP_RECV_BUF_SZ, MALLOC_CAP_SPIRAM);
    if (resp) {
        resp[0] = '\0';
    }
    http_sm_unlock();

    body = http_payload_build_register_or_login();

    uint64_t req_start = now_ms();
    http_result_t r = http_post_api(path, body ? body : "{\"code\":0}", resp, HTTP_RECV_BUF_SZ, 10);
    LOG_HTTP_INFO("%s request elapsed=%llums", need_register ? "register" : "login",
                  (unsigned long long)(now_ms() - req_start));

    if (!http_sm_lock(portMAX_DELAY)) {
        if (body) {
            free(body);
        }
        if (!resp_from_ctx && resp) {
            free(resp);
        }
        return;
    }

    LOG_HTTP_INFO("%s result: http_code=%d err=%d", need_register ? "register" : "login", r.http_code, r.err);
    http_sm_record_http_result(ctx, need_register ? "register" : "login", req_start, r);
    if (r.err == HTTP_OK && r.http_code == 200) {
        cJSON *obj = cJSON_Parse(resp);
        if (obj) {
            if (parse_login_response(ctx, obj, need_register)) {
                uint64_t now = now_ms();
                ctx->http_login_valid = true;
                http_sm_clear_http_failure_window(ctx);
                http_sm_set_status(HTTP_CLIENT_STATUS_ONLINE);

                /* Fresh login means fresh MQTT config. Rebuild MQTT immediately
                 * so the connection/session matches the server response we just accepted. */
                rebuild_mqtt_connection(ctx);

                /* Treat the login moment as the starting point of MQTT health.
                 * mqtt_client will take over and refresh this once it declares itself alive. */
                ctx->last_mqtt_healthy_ms = now;

                /* Newly logged-in devices should report more aggressively for a
                 * short period so server/device state converges faster. */
                ctx->short_heart_window_enabled = true;
                ctx->short_heart_window_start_ms = now;
                ctx->short_heart_window_duration_ms = LOGIN_SHORT_HEART_WINDOW_MS;
                ctx->next_http_update_ms = now + LOGIN_UPDATE_DELAY_MS;
                LOG_HTTP_INFO("login ok -> enable short heart window");
            } else {
                http_sm_note_http_login_failure(ctx, now_ms());
                http_sm_mark_http_offline(ctx, "login response parse failed");
            }
            cJSON_Delete(obj);
        } else {
            http_sm_note_http_login_failure(ctx, now_ms());
            http_sm_mark_http_offline(ctx, "login response json parse failed");
        }
        if (need_register) {
            nvs_config_set_bool(NVS_CONFIG_HTTP_SERVER_REGISTER, true);
        }
    } else {
        LOG_HTTP_ERROR("%s failed: http_code=%d err=%d", need_register ? "register" : "login", r.http_code, r.err);
        http_sm_note_http_login_failure(ctx, now_ms());
        http_sm_mark_http_offline(ctx, need_register ? "register request failed" : "login request failed");
    }

    if (body) {
        free(body);
    }
    if (!resp_from_ctx && resp) {
        free(resp);
    }

    ctx->http_request_inflight = false;
    ctx->last_http_login_attempt_ms = now_ms();
    http_sm_unlock();
}

static void http_sm_handle_mqtt_lifecycle(http_sm_ctx_t *ctx, http_sm_runtime_t *rt)
{
    if (ctx->http_request_inflight || !ctx->http_login_valid || !ctx->mqtt_config_ready) {
        return;
    }

    /* MQTT recovery is intentionally coarse:
     * - mqtt_client handles short-term connect/session details
     * - http_client_sm only cares whether MQTT stayed unhealthy long enough
     *   that we should throw HTTP back to login and start from scratch */
    uint64_t mqtt_unhealthy_ms = elapsed_ms(rt->now, ctx->last_mqtt_healthy_ms);
    if (rt->mqtt_st != MQTT_STATUS_ONLINE &&
        ctx->last_mqtt_healthy_ms > 0 &&
        mqtt_unhealthy_ms > MQTT_RECOVERY_TIMEOUT_MS) {
        LOG_HTTP_WARN("mqtt offline for %llu ms, return to http login",
                      (unsigned long long)mqtt_unhealthy_ms);
        http_sm_mark_http_offline(ctx, "mqtt offline");
        return;
    }

}

static void http_sm_handle_heart(http_sm_ctx_t *ctx, const http_sm_runtime_t *rt)
{
    bool shortwin = ctx->short_heart_window_enabled &&
                    ctx->short_heart_window_duration_ms > 0 &&
                    (elapsed_ms(rt->now, ctx->short_heart_window_start_ms) < ctx->short_heart_window_duration_ms);
    bool upgrade_short = is_upgrade_short_heart(ctx);
    uint64_t heart_gap = (upgrade_short || shortwin) ? SHORT_HEART_INTERVAL_MS : HEART_INTERVAL_MS;

    /* Heart is sent over MQTT only after the full chain is healthy:
     * network stable -> login valid -> MQTT config ready -> MQTT online. */
    if (!ctx->http_request_inflight &&
        ctx->http_login_valid &&
        ctx->mqtt_config_ready &&
        rt->time_ok &&
        ctx->mqtt_heart_flag &&
        rt->mqtt_st == MQTT_STATUS_ONLINE &&
        ctx->mqtt_s.pub_topic_num > 0 &&
        (elapsed_ms(rt->now, ctx->last_mqtt_heart_publish_ms) > heart_gap)) {
        char *heart = NULL;
        const char *payload = http_payload_build_heart_or_static(&heart);
        if (mqtt_client_publish(ctx->mqtt_s.pub_topic[0], payload, 0, false) == 0) {
            LOG_HTTP_INFO("mqtt heart pub ok");
            /* Only advance the cadence timestamp on successful publish.
             * Failed publish should be retried on the next loop. */
            ctx->last_mqtt_heart_publish_ms = now_ms();
        } else {
            LOG_HTTP_WARN("mqtt heart pub failed");
        }
        if (heart) {
            free(heart);
        }
        return;
    }

}

static void http_sm_handle_update(http_sm_ctx_t *ctx, const http_sm_runtime_t *rt)
{
    bool resp_from_ctx = false;
    char *body = NULL;
    char *resp = NULL;
    uint64_t update_due_late_ms = 0;

    if (!http_sm_lock(portMAX_DELAY)) {
        return;
    }

    /* Update checks are deliberately lower priority than login/heart. They only
     * run after login is valid, clock is synced, and the normal update interval
     * has elapsed. */
    if (ctx->http_request_inflight ||
        !ctx->http_login_valid ||
        !rt->time_ok ||
        ctx->global_state->SYSTEM_MODULE.is_firmware_update ||
        (ctx->next_http_update_ms > 0 && rt->now < ctx->next_http_update_ms)) {
        http_sm_unlock();
        return;
    }

    ctx->http_request_inflight = true;
    update_due_late_ms = (ctx->next_http_update_ms > 0) ? elapsed_ms(rt->now, ctx->next_http_update_ms) : 0;
    resp_from_ctx = (ctx->recv_buf != NULL);
    resp = resp_from_ctx ? ctx->recv_buf : (char *)heap_caps_malloc(HTTP_RECV_BUF_SZ, MALLOC_CAP_SPIRAM);
    if (resp) {
        resp[0] = '\0';
    }
    http_sm_unlock();

    body = http_payload_build_update();

    uint64_t req_start = now_ms();
    LOG_HTTP_INFO("update request start: path=/api/v1/device/update due_late=%llums",
                  (unsigned long long)update_due_late_ms);
    http_result_t ur = http_post_api("/api/v1/device/update", body ? body : "{\"code\":0}", resp, HTTP_RECV_BUF_SZ, 10);
    LOG_HTTP_INFO("update request elapsed=%llums",
                  (unsigned long long)(now_ms() - req_start));

    if (!http_sm_lock(portMAX_DELAY)) {
        if (body) {
            free(body);
        }
        if (!resp_from_ctx && resp) {
            free(resp);
        }
        return;
    }

    LOG_HTTP_INFO("update result: http_code=%d err=%d", ur.http_code, ur.err);
    http_sm_record_http_result(ctx, "update", req_start, ur);

    if (ur.err == HTTP_OK && ur.http_code == 200 && resp && *resp) {
        upgrade_image_info_t upg;
        cJSON *obj = cJSON_Parse(resp);
        if (obj && upgrade_info_parse_from_update_response(obj, &upg)) {
            LOG_HTTP_INFO("upgrade found: app=%s md5=%s",
                          upg.app_version, upg.md5sum);
            if (upgrade_info_should_apply(&upg)) {
                int urc = upgrade_manager_trigger(ctx->global_state, &upg);
                if (urc == ERR_OK) {
                    LOG_HTTP_WARN("start OTA upgrade from update response");
                } else if (urc == ERR_BUSY) {
                    LOG_HTTP_INFO("OTA already running, skip duplicate trigger");
                } else {
                    LOG_HTTP_WARN("OTA trigger failed rc=%d", urc);
                }
            }
        }
        if (obj) {
            cJSON_Delete(obj);
        }
    }

    if (body) {
        free(body);
    }
    if (!resp_from_ctx && resp) {
        free(resp);
    }

    ctx->http_request_inflight = false;
    ctx->next_http_update_ms = now_ms() + UPDATE_INTERVAL_MS;
    http_sm_unlock();
}

static void http_sm_task(void *arg)
{
    http_sm_ctx_t *ctx = (http_sm_ctx_t *)arg;
    if (!ctx) { vTaskDelete(NULL); return; }
    bool need_wifi_reinit = false;

    /* Initialize cadence timestamps so the very first loop does not publish
     * heart/update immediately before login has established valid state. */
    ctx->last_mqtt_heart_publish_ms = now_ms();
    ctx->next_http_update_ms = now_ms() + UPDATE_INTERVAL_MS;
    ctx->last_http_login_attempt_ms = 0;
    ctx->last_mqtt_healthy_ms = 0;
    ctx->first_http_login_failure_ms = 0;
    ctx->last_wifi_reinit_ms = 0;
    for(;;){
        if (!http_sm_lock(pdMS_TO_TICKS(100))) {
            LOG_HTTP_WARN("http_sm lock timeout, skip one loop");
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        http_sm_runtime_t rt = {
            .now = now_ms(),
            .time_ok = clock_ready(ctx),
        };

        http_sm_refresh_network_state(ctx, &rt);
        if (!rt.net_ok) {
            http_sm_handle_network_loss(ctx);
            http_sm_unlock();
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        http_sm_refresh_mqtt_state(ctx, &rt);
        http_sm_unlock();

        http_sm_handle_login(ctx, &rt);

        if (!http_sm_lock(pdMS_TO_TICKS(100))) {
            LOG_HTTP_WARN("http_sm lock timeout after login, skip one loop");
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        /* login/update may block for seconds. Refresh the runtime snapshot before
         * evaluating any post-login MQTT lifecycle or heartbeat decisions. */
        rt.now = now_ms();
        rt.time_ok = clock_ready(ctx);
        http_sm_refresh_network_state(ctx, &rt);
        if (!rt.net_ok) {
            http_sm_handle_network_loss(ctx);
            http_sm_unlock();
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        /* The order inside one loop matters:
         * 1. refresh MQTT snapshot
         * 2. ensure login/session config
         * 3. reevaluate MQTT after login may have rebuilt it
         * 4. run lifecycle / heart / update side effects */
        http_sm_refresh_mqtt_state(ctx, &rt);
        http_sm_log_heap_diag(ctx, &rt, "loop");
        need_wifi_reinit = http_sm_prepare_fake_online_recovery(ctx, &rt);
        http_sm_handle_mqtt_lifecycle(ctx, &rt);
        http_sm_handle_heart(ctx, &rt);
        http_sm_unlock();
        if (need_wifi_reinit) {
            http_sm_run_wifi_reinit(ctx);
        }
        http_sm_handle_update(ctx, &rt);
        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

/* Facade to start state machine when base_url is set */
int http_client_init_sm(const char *base_url, GlobalState *global_state)
{
    if (!base_url || !*base_url || !global_state) return -1;
    if (g_ctx) { http_client_stop_sm(); }
    http_sm_set_status(HTTP_CLIENT_STATUS_OFFLINE);
    g_ctx = (http_sm_ctx_t *)heap_caps_malloc(sizeof(http_sm_ctx_t), MALLOC_CAP_SPIRAM);
    if (!g_ctx) return -1;
    memset(g_ctx, 0, sizeof(*g_ctx));
    g_ctx->global_state = global_state;
    http_payload_set_global_state(global_state);
    snprintf(g_ctx->base_url, sizeof(g_ctx->base_url), "%s", base_url);
    g_ctx->verify_tls = (strncasecmp(base_url, "https", 5) == 0);
    g_ctx->recv_buf = (char *)heap_caps_malloc(HTTP_RECV_BUF_SZ, MALLOC_CAP_SPIRAM);
    g_lock = xSemaphoreCreateMutex();
    BaseType_t task_ret = pdFAIL;
    if (g_ctx->recv_buf && g_lock) {
        task_ret = xTaskCreateWithCaps(http_sm_task, "http_sm", 8192, (void *)g_ctx, tskIDLE_PRIORITY+3, &g_task, MALLOC_CAP_SPIRAM);
        if (task_ret != pdPASS) {
            LOG_HTTP_WARN("http_sm task create with PSRAM failed, fallback to internal RAM");
            task_ret = xTaskCreate(http_sm_task, "http_sm", 8192, (void *)g_ctx, tskIDLE_PRIORITY+3, &g_task);
        }
    }
    if (!g_ctx->recv_buf || !g_lock || task_ret != pdPASS) {
        if (g_task) { vTaskDelete(g_task); g_task = NULL; }
        if (g_lock) { vSemaphoreDelete(g_lock); g_lock = NULL; }
        if (g_ctx) {
            if (g_ctx->recv_buf) free(g_ctx->recv_buf);
            free(g_ctx);
            g_ctx = NULL;
        }
        return -1;
    }
    return 0;
}

void http_client_stop_sm(void)
{
    http_sm_set_status(HTTP_CLIENT_STATUS_OFFLINE);
    if (g_task){ vTaskDelete(g_task); g_task = NULL; }
    if (g_lock){ vSemaphoreDelete(g_lock); g_lock = NULL; }
    mqtt_client_deinit();
    if (g_ctx){ mqtt_server_clear_ca_cert(&g_ctx->mqtt_s); if (g_ctx->recv_buf) free(g_ctx->recv_buf); free(g_ctx); g_ctx = NULL; }
}

void http_client_update_sm_base_url(const char *base_url)
{
    if (!base_url || !*base_url) return;
    bool need_mqtt_deinit = false;
    if (g_lock) xSemaphoreTake(g_lock, portMAX_DELAY);
    if (g_ctx){
        memset(g_ctx->base_url, 0, sizeof(g_ctx->base_url));
        snprintf(g_ctx->base_url, sizeof(g_ctx->base_url), "%s", base_url);
        g_ctx->verify_tls = (strncasecmp(base_url, "https", 5) == 0);
        /* Force relogin/re-register against the new server URL. */
        g_ctx->http_login_valid = false;
        g_ctx->mqtt_config_ready = false;
        mqtt_server_clear_ca_cert(&g_ctx->mqtt_s);
        memset(&g_ctx->mqtt_s, 0, sizeof(g_ctx->mqtt_s));
        g_ctx->last_http_login_attempt_ms = 0;
        g_ctx->last_mqtt_healthy_ms = 0;
        g_ctx->short_heart_window_enabled = false;
        need_mqtt_deinit = true;
    }
    if (g_lock) xSemaphoreGive(g_lock);
    http_sm_set_status(HTTP_CLIENT_STATUS_OFFLINE);
    if (need_mqtt_deinit) {
        mqtt_client_deinit();
    }
}

int http_client_set_sm_short_heart(void)
{
    uint64_t now = 0;

    if (!g_ctx || !g_lock) {
        return -1;
    }
    if (xSemaphoreTake(g_lock, 0) != pdTRUE) {
        LOG_HTTP_WARN("set short_heart skipped: lock busy");
        return -2;
    }
    now = now_ms();
    g_ctx->short_heart_window_enabled = true;
    g_ctx->short_heart_window_start_ms = now;
    g_ctx->short_heart_window_duration_ms = CMD_SHORT_HEART_WINDOW_MS;
    if (now > g_ctx->last_mqtt_heart_publish_ms && (now - g_ctx->last_mqtt_heart_publish_ms) < 2000ULL) {
        g_ctx->last_mqtt_heart_publish_ms = now - 2000ULL;
    }
    xSemaphoreGive(g_lock);
    return 0;
}

int http_client_publish_sm_heart_now(uint32_t wait_ms)
{
    char topic[MQTT_TOPIC_MAX_LEN] = {0};
    const char *upgrade_status = "";
    int upgrade_progress = 0;
    int upgrade_errcode = 0;

    if (!g_ctx || !g_lock) {
        return -1;
    }
    if (!http_sm_lock(pdMS_TO_TICKS(500))) {
        LOG_HTTP_WARN("heart now skipped: lock busy");
        return -2;
    }

    if (!g_ctx->http_login_valid ||
        !g_ctx->mqtt_config_ready ||
        !g_ctx->mqtt_heart_flag ||
        g_ctx->mqtt_s.pub_topic_num == 0 ||
        mqtt_client_get_status() != MQTT_STATUS_ONLINE) {
        LOG_HTTP_WARN("heart now skipped: login_valid=%d mqtt_ready=%d heart_flag=%d mqtt_st=%d pub_num=%d",
                      g_ctx->http_login_valid ? 1 : 0,
                      g_ctx->mqtt_config_ready ? 1 : 0,
                      g_ctx->mqtt_heart_flag ? 1 : 0,
                      (int)mqtt_client_get_status(),
                      (int)g_ctx->mqtt_s.pub_topic_num);
        http_sm_unlock();
        return -3;
    }

    snprintf(topic, sizeof(topic), "%s", g_ctx->mqtt_s.pub_topic[0]);
    if (g_ctx->global_state) {
        const SystemModule *module = &g_ctx->global_state->SYSTEM_MODULE;
        upgrade_status = module->upgrade_status;
        upgrade_progress = module->upgrade_progress;
        upgrade_errcode = module->upgrade_errcode;
    }
    http_sm_unlock();

    char *heart = NULL;
    const char *payload = http_payload_build_heart_or_static(&heart);
    if (!heart) {
        LOG_HTTP_WARN("heart now using static fallback: build payload failed");
    }

    int rc = mqtt_client_publish(topic, payload, 1, false);
    if (heart) {
        free(heart);
    }
    if (rc != 0) {
        LOG_HTTP_WARN("heart now publish failed rc=%d upgrade=%s progress=%d err=%d",
                      rc,
                      upgrade_status ? upgrade_status : "",
                      upgrade_progress,
                      upgrade_errcode);
        return -5;
    }

    if (http_sm_lock(pdMS_TO_TICKS(100))) {
        g_ctx->last_mqtt_heart_publish_ms = now_ms();
        http_sm_unlock();
    }

    LOG_HTTP_INFO("heart now pub ok wait=%ums upgrade=%s progress=%d err=%d",
                  (unsigned)wait_ms,
                  upgrade_status ? upgrade_status : "",
                  upgrade_progress,
                  upgrade_errcode);
    if (wait_ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(wait_ms));
    }
    return 0;
}

HTTP_CLIENT_STATUS_E http_client_get_sm_status(void)
{
    return g_http_status;
}

bool http_client_get_diagnostics(http_client_diagnostics_t *out)
{
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->status = g_http_status;
    if (!g_ctx || !g_lock) {
        return false;
    }
    if (xSemaphoreTake(g_lock, pdMS_TO_TICKS(100)) != pdTRUE) {
        return false;
    }
    out->status = g_http_status;
    out->login_valid = g_ctx->http_login_valid;
    out->request_inflight = g_ctx->http_request_inflight;
    snprintf(out->last_operation, sizeof(out->last_operation), "%s", g_ctx->last_http_operation);
    out->last_login_ms = g_ctx->last_http_login_ms;
    out->last_update_ms = g_ctx->last_http_update_ms;
    out->next_update_ms = g_ctx->next_http_update_ms;
    out->last_http_code = g_ctx->last_http_code;
    out->last_err = g_ctx->last_http_err;
    out->last_elapsed_ms = g_ctx->last_http_elapsed_ms;
    out->consecutive_failures = g_ctx->consecutive_http_failures;
    network_monitor_get_dns_probe_snapshot(&out->dns_probe);
    xSemaphoreGive(g_lock);
    return true;
}
