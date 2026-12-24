/*
 * cloud_miner.c - puts the cloud into the rest of the firmware
 *
 * Part of the StarMiner firmware, a modified version of ESP-Miner
 * (https://github.com/bitaxeorg/ESP-Miner).
 *
 * Copyright (C) 2026 StarMiner, https://github.com/ustarminer
 * Written by SatSmith, https://github.com/satsmith
 *
 * SPDX-License-Identifier: GPL-3.0-only
 * The text of the licence is in the file LICENSE.
 *
 *
 * Two halves. The first one is what cloud_link.c needs from the miner: the report, the settings,
 * somebody who carries out a command.
 *
 * The second one is what the miner wants to know about its cloud. The screen, the diagnostics page
 * and the update ask for it through two old interfaces, http_client.h and mqtt_client.h, from the
 * time when there were two connections, one for each. Now there is one, but the questions are still
 * the same, so they are answered here and nobody else has to change.
 */

#include <stdlib.h>
#include <string.h>

#include "sdkconfig.h"

#include "ble/gatt_service.h"
#include "cloud_identity.h"
#include "cloud_link.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "global_state.h"
#include "http_client/http_client.h"
#include "http_client/http_client_internal.h"
#include "mbedtls/platform_util.h"
#include "mqtt/mqtt_client.h"
#include "network_monitor.h"
#include "nvs_config.h"
#include "secret_token.h"
#include "tcp_service/tcp_handler.h"

static const char *TAG = "cloud_miner";

static GlobalState *s_state;

/* ---- what the cloud needs from the miner ------------------------------------------------------- */

static bool has_network(void)
{
    return s_state->SYSTEM_MODULE.is_connected && s_state->SYSTEM_MODULE.ip_addr_str[0] != '\0';
}

static bool copy_setting(NvsConfigKey key, char *out, size_t size)
{
    char *text = nvs_config_get_string(key);
    const size_t length = text ? strlen(text) : 0;
    const bool ok = length > 0 && length < size;
    if (ok) memcpy(out, text, length + 1);
    if (text) mbedtls_platform_zeroize(text, length); // one of them is a key
    free(text);
    return ok;
}

static bool get_id(char *id, size_t size)
{
    return copy_setting(NVS_CONFIG_DUID, id, size);
}

static bool get_app_key(char *key, size_t size)
{
    return copy_setting(NVS_CONFIG_SECRET_KEY, key, size);
}

/* The lists behind the two boxes "frequency" and "core voltage" on the web page; zero ends them. */
static void get_range(const uint16_t *options, uint16_t *min, uint16_t *max)
{
    *min = *max = options ? options[0] : 0;
    for (; options && *options; options++) {
        if (*options < *min) *min = *options;
        if (*options > *max) *max = *options;
    }
}

static void get_limits(cloud_limits_t *limits)
{
    const AsicConfig *asic = &s_state->DEVICE_CONFIG.family.asic;
    get_range(asic->frequency_options, &limits->min_frequency, &limits->max_frequency);
    get_range(asic->voltage_options, &limits->min_voltage, &limits->max_voltage);
}

/* Does the same as the command on the local network. Whether it is allowed was checked before. */
static char *handle(const char *path, const char *param)
{
    tcp_handler_request_t *request = heap_caps_calloc(1, sizeof(*request), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!request) return NULL;
    char *answer = NULL;
    if (strlen(path) < sizeof(request->path) && strlen(param) < sizeof(request->body)) {
        request->type = TH_TYPE_LOCAL; // plain JSON, without the headers of a web server
        request->tick = 1;             // the answer gets the right one later
        strcpy(request->path, path);
        strcpy(request->body, param);
        answer = tcpHandlerDoFunc(request).Result;
    }
    free(request);
    return answer;
}

static char *get_info(void)
{
    return handle("/api/v1/info", "");
}

static char *get_report(void)
{
    char *report = NULL;
    http_payload_build_heart_or_static(&report);
    return report;
}

/*
 * Two flags in the settings say how far an app has got. The miner is in an app when both are set.
 *
 *                        "registered"   "bound"
 *     CLOUD_APP_OUT          no       as it is     an app on the local network can add the miner
 *     CLOUD_APP_READY        yes      as it is     the app has been waiting for this
 *     CLOUD_APP_IN           yes          yes
 *     with a new key         no           no       see lock_app_out()
 *
 * "Bound" also decides about Bluetooth: while it is not set, every phone nearby can pair with the
 * miner. So nothing that comes from the cloud ever takes it back. "Your owner has removed you from
 * the app" may be true or not, but either way it must not open a door at home. Only somebody who is
 * there can do that, with a verification on the web page or with a factory reset.
 *
 * The settings have a queue, and a setter does nothing when it finds the right value in place, even
 * if the opposite is still waiting in that queue. The app's question and our answer come within a
 * few milliseconds, so that does happen. Therefore this job stands in the same queue itself.
 */
typedef struct {
    cloud_app_t app;
    const char *key; // a new key for the app; NULL: keep the one there is
    bool changed;    // whether that made a difference
} app_job_t;

static esp_err_t app_job(void *context)
{
    app_job_t *job = context;
    if (cloud_identity_is_resetting()) return ESP_OK; // a factory reset is clearing them right now
    job->changed = job->key || nvs_config_get_bool(NVS_CONFIG_HTTP_SERVER_REGISTER) != (job->app != CLOUD_APP_OUT) ||
                   (job->app == CLOUD_APP_IN && !nvs_config_get_bool(NVS_CONFIG_HTTP_SERVER_BIND_USER));
    if (!job->changed) return ESP_OK;
    const esp_err_t key = job->key ? nvs_config_set_string_sync(NVS_CONFIG_SECRET_KEY, job->key) : ESP_OK;
    const esp_err_t registered = nvs_config_set_bool_sync(NVS_CONFIG_HTTP_SERVER_REGISTER, job->app != CLOUD_APP_OUT);
    const esp_err_t bound = job->key || job->app == CLOUD_APP_IN
                                ? nvs_config_set_bool_sync(NVS_CONFIG_HTTP_SERVER_BIND_USER, job->app == CLOUD_APP_IN)
                                : ESP_OK;
    return key != ESP_OK ? key : registered != ESP_OK ? registered : bound;
}

static bool run_app_job(app_job_t job)
{
    const esp_err_t err = nvs_config_run_sync(app_job, &job);
    if (err != ESP_OK) ESP_LOGE(TAG, "cannot store the state of the app: %s", esp_err_to_name(err));
    return job.changed;
}

static void set_app(cloud_app_t app)
{
    // The cloud may say the same thing many times. Only news is a reason to start Bluetooth again: it is
    // open for new phones now, or it is not any more.
    if (run_app_job((app_job_t){.app = app})) gatt_service_restart(false);
}

static void lock_app_out(void)
{
    char key[96];
    if (create_secret_key(key, sizeof(key)) != 0) {
        ESP_LOGE(TAG, "cannot make a new key for the app");
        key[0] = '\0'; // no key, no commands; the next start makes one
    }
    run_app_job((app_job_t){.app = CLOUD_APP_OUT, .key = key});
    mbedtls_platform_zeroize(key, sizeof(key));
    gatt_service_restart(true); // it has read the old key when it started
}

static const cloud_miner_t s_miner = {
    .host = CONFIG_STARMINER_CLOUD_HOST,
    .port = CONFIG_STARMINER_CLOUD_PORT,
    .has_network = has_network,
    .get_id = get_id,
    .get_app_key = get_app_key,
    .get_limits = get_limits,
    .get_info = get_info,
    .get_report = get_report,
    .handle = handle,
    .set_app = set_app,
    .lock_app_out = lock_app_out,
};

/* ---- what the miner wants to know: http_client.h ----------------------------------------------- */

int http_client_init_with_url(const char *base_url, GlobalState *global_state)
{
    (void)base_url; // the address of the cloud is part of the firmware
    if (!global_state) return -1;
    s_state = global_state;
    http_payload_set_global_state(global_state);
    if (nvs_config_get_bool(NVS_CONFIG_HTTP_SERVER_REGISTER) && !nvs_config_get_bool(NVS_CONFIG_HTTP_SERVER_BIND_USER)) {
        run_app_job((app_job_t){.app = CLOUD_APP_OUT}); // the power went off while an app was adding the miner
    }
    return cloud_link_start(&s_miner) ? 0 : -1;
}

void http_client_deinit(void)
{
}

/*
 * The app is adding the miner. It sends the address of the server that it uses itself, but this
 * miner has only one way into the cloud, and that one does not change because of a message from the
 * local network. So the address is ignored, and only the wish counts.
 */
void http_client_update_base_url(const char *base_url)
{
    (void)base_url;
    cloud_link_press(CLOUD_PRESS_PAIR, (cloud_ticks_t){0});
}

int http_set_base_url(const char *base_url)
{
    return base_url && *base_url ? 0 : -1;
}

int http_set_task_short_heart(void)
{
    cloud_link_report_often();
    return 0;
}

int http_client_publish_heart_now(uint32_t wait_ms)
{
    (void)wait_ms;
    return cloud_link_report_now() ? 0 : -1;
}

static bool is_online(void)
{
    cloud_view_t view;
    cloud_link_view(&view);
    return view.online;
}

HTTP_CLIENT_STATUS_E http_client_get_status(void)
{
    return is_online() ? HTTP_CLIENT_STATUS_ONLINE : HTTP_CLIENT_STATUS_OFFLINE;
}

/* False while the cloud is off. Otherwise the firmware would complain about a server that does not
 * answer, although nobody has asked it anything. */
bool http_client_get_diagnostics(http_client_diagnostics_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->status = HTTP_CLIENT_STATUS_OFFLINE;
    network_monitor_get_dns_probe_snapshot(&out->dns_probe);
    cloud_view_t view;
    cloud_link_view(&view);
    if (!view.on) return false;
    out->status = view.online ? HTTP_CLIENT_STATUS_ONLINE : HTTP_CLIENT_STATUS_OFFLINE;
    out->login_valid = view.online;
    out->request_inflight = view.reason == CLOUD_REASON_CONNECTING;
    strcpy(out->last_operation, "login");
    out->last_login_ms = view.last_word;
    out->consecutive_failures = view.failures;
    return true;
}

/*
 * The firmware can ask the cloud for the height of the block chain. It also asks public web sites
 * for it, and that works without any cloud, so there is no such service here: every request gets
 * the answer "not possible", and the next source is asked.
 */
static http_result_t not_possible(char *resp, size_t max_len)
{
    if (resp && max_len) resp[0] = '\0';
    return (http_result_t){.http_code = -1, .err = HTTP_ERROR_INIT};
}

http_result_t http_get_api(const char *api_path, char *resp, size_t max_len, int timeout_s)
{
    (void)api_path, (void)timeout_s;
    return not_possible(resp, max_len);
}

http_result_t http_post_api(const char *api_path, const char *json_body, char *resp, size_t max_len, int timeout_s)
{
    (void)api_path, (void)json_body, (void)timeout_s;
    return not_possible(resp, max_len);
}

http_result_t http_download_api_file(const char *api_path, const char *dest_path, int timeout_s)
{
    (void)api_path, (void)dest_path, (void)timeout_s;
    return not_possible(NULL, 0);
}

http_result_t http_download_file(const char *url, const char *dest_path, int timeout_s)
{
    (void)url, (void)dest_path, (void)timeout_s;
    return not_possible(NULL, 0);
}

http_result_t http_request_cookie(const char *method, const char *url, const char *body, const char *content_type,
                                  const char *cookie_file, char *resp, size_t max_len, int timeout_s)
{
    (void)method, (void)url, (void)body, (void)content_type, (void)cookie_file, (void)timeout_s;
    return not_possible(resp, max_len);
}

/* ---- and mqtt_client.h --------------------------------------------------------------------- */

/* Only the old connection was started from outside. Ours starts by itself. */
int mqtt_client_init(const char *host, int port, const char *user, const char *passwd, const char *const *pub_topics,
                     uint8_t pub_topic_num, const char *const *sub_topics, uint8_t sub_topic_num,
                     const char *ca_cert_pem, bool tls_verify_hostname)
{
    (void)host, (void)port, (void)user, (void)passwd, (void)pub_topics, (void)pub_topic_num;
    (void)sub_topics, (void)sub_topic_num, (void)ca_cert_pem, (void)tls_verify_hostname;
    return -1;
}

void mqtt_client_deinit(void)
{
}

int mqtt_client_publish(const char *topic, const char *payload, int qos, bool retain)
{
    (void)topic, (void)payload, (void)qos, (void)retain;
    return -1;
}

mqtt_status_e mqtt_client_get_status(void)
{
    cloud_view_t view;
    cloud_link_view(&view);
    if (view.online) return MQTT_STATUS_ONLINE;
    return view.reason == CLOUD_REASON_CONNECTING ? MQTT_STATUS_CONNECTING : MQTT_STATUS_OFFLINE;
}

mqtt_health_e mqtt_client_get_health(void)
{
    return is_online() ? MQTT_HEALTH_ONLINE_IDLE : MQTT_HEALTH_OFFLINE;
}

bool mqtt_client_is_alive(void)
{
    return is_online();
}

uint64_t mqtt_client_get_last_rx_ms(void)
{
    cloud_view_t view;
    cloud_link_view(&view);
    return view.last_word;
}

bool mqtt_client_get_diagnostics(mqtt_client_diagnostics_t *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->status = mqtt_client_get_status();
    out->health = mqtt_client_get_health();
    out->keepalive_s = 60;
    out->last_rx_ms = mqtt_client_get_last_rx_ms();
    return out->status != MQTT_STATUS_OFFLINE;
}
