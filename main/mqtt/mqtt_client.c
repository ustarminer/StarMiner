#include "mqtt/mqtt_client.h"

#include <stdio.h>
#include <string.h>
#include <ctype.h>
#include <stdlib.h>
#include <inttypes.h>
#include <stdint.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_system.h"
#include "esp_timer.h"
#include <mqtt_client.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "cJSON.h"
#include "http_client/http_client.h"
#include "tcp_service/tcp_handler.h"
#include "nvs_config.h"
#include "errcode.h"
#include "secret_token.h"

#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
#include "esp_crt_bundle.h"
#endif

#define MQTT_MAX_TOPICS 8
#define MQTT_TOPIC_MAX_LEN 128
#define MQTT_URI_MAX_LEN 160
#define MQTT_USER_MAX_LEN 64
#define MQTT_PASS_MAX_LEN 64
#define MQTT_CLIENT_ID_MAX_LEN 13
#define MQTT_CA_CERT_MAX_LEN 4096
#define MQTT_KEEPALIVE_S 60
#define MQTT_RECONNECT_TIMEOUT_MS 5000
#define MQTT_CMD_DEDUP_CACHE_SIZE 8
#define MQTT_CMD_DEDUP_WINDOW_MS 10000ULL
#define MQTT_CMD_RESULT_CACHE_LEN 512
#define MQTT_ACTIVE_WINDOW_MS (5ULL * 60ULL * 1000ULL)
#define MQTT_LOCK_TIMEOUT_MS 1000
#define MQTT_INIT_LOCK_TIMEOUT_MS 5000
#define MQTT_DEINIT_LOCK_TIMEOUT_MS 2000
#define MQTT_CMD_QUEUE_LEN 8
#define MQTT_CMD_QUEUE_SEND_TIMEOUT_MS 100
#define MQTT_CMD_WORKER_STACK 8192
#define MQTT_CMD_BODY_MAX 1024

typedef struct {
    /* Topics are copied at login time and stay immutable until the next init. */
    char pub_topics[MQTT_MAX_TOPICS][MQTT_TOPIC_MAX_LEN];
    char sub_topics[MQTT_MAX_TOPICS][MQTT_TOPIC_MAX_LEN];
    uint8_t pub_topic_num;
    uint8_t sub_topic_num;
} mqtt_topics_t;

typedef struct {
    /* Dedup key is (duid, cmd, tick) within a short replay window. */
    bool valid;
    char duid[96];
    char cmd[96];
    uint32_t tick;
    uint64_t ts_ms;
    char result[MQTT_CMD_RESULT_CACHE_LEN];
    int result_len;
} mqtt_cmd_dedup_entry_t;

typedef struct {
    /* Connection/session inputs produced by HTTP login. */
    char uri[MQTT_URI_MAX_LEN];
    char user[MQTT_USER_MAX_LEN];
    char passwd[MQTT_PASS_MAX_LEN];
    char client_id[MQTT_CLIENT_ID_MAX_LEN];
    char *ca_cert_pem;
    mqtt_topics_t topics;
} mqtt_connection_config_t;

typedef struct {
    /* MQTT command result cache used to suppress duplicate command execution. */
    mqtt_cmd_dedup_entry_t entries[MQTT_CMD_DEDUP_CACHE_SIZE];
    int next;
} mqtt_command_state_t;

typedef struct {
    char duid[96];
    char cmd[96];
    uint32_t tick;
    uint32_t generation;
    uint64_t enqueue_ms;
    char body[MQTT_CMD_BODY_MAX];
} mqtt_cmd_work_item_t;

typedef struct {
    esp_mqtt_client_handle_t client;
    /* Split runtime into config vs command state so the structure matches the
     * module's two responsibilities: maintain one MQTT session and dedup MQTT commands. */
    mqtt_connection_config_t conn;
    mqtt_command_state_t cmd;
    int last_disconnect_errno;
    int last_error_type;
    uint32_t duplicate_cmd_count;
} mqtt_runtime_t;

static const char *TAG = "mqtt_client";
static SemaphoreHandle_t s_lock = NULL;
static mqtt_runtime_t *s_rt = NULL;
static volatile mqtt_status_e s_status = MQTT_STATUS_OFFLINE;
static volatile uint64_t s_last_rx_ms = 0;
static volatile uint64_t s_connecting_since_ms = 0;
static volatile bool s_shutting_down = false;
static volatile uint32_t s_generation = 0;
static QueueHandle_t s_cmd_queue = NULL;
static TaskHandle_t s_cmd_worker_task = NULL;
static SemaphoreHandle_t s_cmd_state_lock = NULL;

static int mqtt_runtime_ensure(void)
{
    if (s_rt) {
        return 0;
    }
    s_rt = (mqtt_runtime_t *)heap_caps_malloc(sizeof(mqtt_runtime_t), MALLOC_CAP_SPIRAM);
    if (!s_rt) {
        ESP_LOGE(TAG, "alloc mqtt runtime in PSRAM failed");
        return -1;
    }
    memset(s_rt, 0, sizeof(*s_rt));
    return 0;
}

static uint64_t now_ms(void)
{
    return (uint64_t)(esp_timer_get_time() / 1000ULL);
}

static void mqtt_log_heap_diag(const char *stage)
{
    ESP_LOGI(TAG,
             "heap diag stage=%s status=%d free_heap=%u free_8bit=%u min_8bit=%u largest_8bit=%u "
             "free_internal=%u min_internal=%u largest_internal=%u "
             "free_spiram=%u min_spiram=%u largest_spiram=%u",
             stage ? stage : "",
             (int)s_status,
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

static void mqtt_set_status(mqtt_status_e status)
{
    /* Status is the published truth consumed by other modules.
     * Internal runtime details should not be inspected directly outside this module. */
    s_status = status;
    if (status == MQTT_STATUS_CONNECTING) {
        s_connecting_since_ms = now_ms();
    } else {
        s_connecting_since_ms = 0;
    }
    if (status == MQTT_STATUS_OFFLINE) {
        s_last_rx_ms = 0;
    }
}

static bool mqtt_lock(TickType_t timeout_ticks)
{
    return s_lock && xSemaphoreTake(s_lock, timeout_ticks) == pdTRUE;
}

static void mqtt_free_ca_cert(void)
{
    if (s_rt && s_rt->conn.ca_cert_pem) {
        free(s_rt->conn.ca_cert_pem);
        s_rt->conn.ca_cert_pem = NULL;
    }
}

static void mqtt_unlock(void)
{
    if (s_lock) {
        xSemaphoreGive(s_lock);
    }
}

static bool mqtt_cmd_state_lock(TickType_t timeout_ticks)
{
    return s_cmd_state_lock && xSemaphoreTake(s_cmd_state_lock, timeout_ticks) == pdTRUE;
}

static void mqtt_cmd_state_unlock(void)
{
    if (s_cmd_state_lock) {
        xSemaphoreGive(s_cmd_state_lock);
    }
}

static void mqtt_cmd_queue_reset(const char *reason)
{
    if (!s_cmd_queue) {
        return;
    }
    UBaseType_t pending = uxQueueMessagesWaiting(s_cmd_queue);
    xQueueReset(s_cmd_queue);
    if (pending > 0) {
        ESP_LOGW(TAG, "cmd queue reset reason=%s dropped=%u", reason ? reason : "", (unsigned)pending);
    } else {
        ESP_LOGI(TAG, "cmd queue reset reason=%s dropped=0", reason ? reason : "");
    }
}

static void mqtt_cmd_dedup_reset(const char *reason)
{
    if (!s_rt) {
        return;
    }
    if (!mqtt_cmd_state_lock(pdMS_TO_TICKS(MQTT_LOCK_TIMEOUT_MS))) {
        ESP_LOGW(TAG, "dedup reset lock timeout reason=%s", reason ? reason : "");
        return;
    }
    memset(&s_rt->cmd, 0, sizeof(s_rt->cmd));
    mqtt_cmd_state_unlock();
    ESP_LOGI(TAG, "dedup reset reason=%s", reason ? reason : "");
}

static uint32_t mqtt_generation_next(const char *reason)
{
    uint32_t generation = ++s_generation;
    ESP_LOGI(TAG, "generation advance reason=%s generation=%" PRIu32, reason ? reason : "", generation);
    return generation;
}

static bool mqtt_generation_current(uint32_t generation)
{
    return generation == s_generation && !s_shutting_down;
}

static bool contains_heart_cmd(const char *data, int len)
{
    static const char kNeedle[] = "/api/v1/heart";
    const int needle_len = (int)sizeof(kNeedle) - 1;
    if (!data || len < needle_len) {
        return false;
    }
    for (int i = 0; i <= len - needle_len; i++) {
        if (memcmp(data + i, kNeedle, (size_t)needle_len) == 0) {
            return true;
        }
    }
    return false;
}

static char *mqtt_build_result_json(int code, const char *path, uint32_t tick)
{
    cJSON *obj = cJSON_CreateObject();
    if (!obj) {
        return NULL;
    }
    cJSON_AddStringToObject(obj, "path", path ? path : "");
    cJSON_AddNumberToObject(obj, "tick", tick);
    cJSON_AddNumberToObject(obj, "code", code);
    cJSON_AddStringToObject(obj, "msg", err_str(code));
    char *out = cJSON_PrintUnformatted(obj);
    cJSON_Delete(obj);
    return out;
}

static int mqtt_publish_result_payload(const char *payload, int payload_len, const char *path)
{
    if (!s_rt || !payload || payload_len <= 0) {
        return -1;
    }
    if (s_shutting_down) {
        return -1;
    }
    if (!mqtt_lock(pdMS_TO_TICKS(MQTT_LOCK_TIMEOUT_MS))) {
        ESP_LOGW(TAG, "cmd result drop: mqtt lock timeout path=%s", path ? path : "");
        return -1;
    }

    /* Command replies prefer the second pub topic when present because login currently
     * returns [user_topic, cmd_topic] in that order. Fall back to the first topic so
     * older/simpler configs still work. */
    const char *topic = NULL;
    if (s_rt->conn.topics.pub_topic_num > 1) {
        topic = s_rt->conn.topics.pub_topics[1];
    } else if (s_rt->conn.topics.pub_topic_num > 0) {
        topic = s_rt->conn.topics.pub_topics[0];
    }
    if (!topic || topic[0] == '\0') {
        ESP_LOGW(TAG, "cmd result drop: no pub topic configured");
        mqtt_unlock();
        return -1;
    }
    if (!s_rt->client) {
        mqtt_unlock();
        return -1;
    }

    int msg_id = esp_mqtt_client_publish(s_rt->client, topic, payload, payload_len, 1, 0);
    mqtt_unlock();
    ESP_LOGI(TAG, "cmd result pub msg_id=%d path=%s len=%d", msg_id, path ? path : "", payload_len);
    return (msg_id >= 0) ? 0 : -1;
}

static mqtt_cmd_dedup_entry_t *mqtt_find_dedup_entry(const char *duid, const char *cmd, uint32_t tick, uint64_t now)
{
    if (!s_rt || !duid || !cmd) {
        return NULL;
    }
    for (int i = 0; i < MQTT_CMD_DEDUP_CACHE_SIZE; i++) {
        mqtt_cmd_dedup_entry_t *e = &s_rt->cmd.entries[i];
        if (!e->valid) {
            continue;
        }
        if (e->tick != tick) {
            continue;
        }
        if (strcmp(e->duid, duid) != 0 || strcmp(e->cmd, cmd) != 0) {
            continue;
        }
        if (now >= e->ts_ms && (now - e->ts_ms) <= MQTT_CMD_DEDUP_WINDOW_MS) {
            return e;
        }
    }
    return NULL;
}

static void mqtt_store_dedup_entry(const char *duid, const char *cmd, uint32_t tick, const char *result, int result_len, uint64_t now)
{
    if (!s_rt || !duid || !cmd) {
        return;
    }
    if (!mqtt_cmd_state_lock(pdMS_TO_TICKS(MQTT_LOCK_TIMEOUT_MS))) {
        ESP_LOGW(TAG, "dedup store lock timeout cmd=%s tick=%" PRIu32, cmd, tick);
        return;
    }
    /* Fixed-size ring buffer keeps dedup memory bounded on small devices. */
    mqtt_cmd_dedup_entry_t *e = &s_rt->cmd.entries[s_rt->cmd.next];
    memset(e, 0, sizeof(*e));
    e->valid = true;
    snprintf(e->duid, sizeof(e->duid), "%s", duid);
    snprintf(e->cmd, sizeof(e->cmd), "%s", cmd);
    e->tick = tick;
    e->ts_ms = now;
    if (result && result_len > 0) {
        if (result_len >= MQTT_CMD_RESULT_CACHE_LEN) {
            result_len = MQTT_CMD_RESULT_CACHE_LEN - 1;
        }
        memcpy(e->result, result, (size_t)result_len);
        e->result[result_len] = '\0';
        e->result_len = result_len;
    }
    s_rt->cmd.next = (s_rt->cmd.next + 1) % MQTT_CMD_DEDUP_CACHE_SIZE;
    mqtt_cmd_state_unlock();
}

typedef struct {
    /* Parsed command request fields; cJSON nodes are owned by root. */
    cJSON *root;
    cJSON *cmd;
    cJSON *duid;
    cJSON *token;
    cJSON *tick;
    cJSON *param;
    uint32_t req_tick;
    bool tick_valid;
} mqtt_cmd_request_t;

static bool mqtt_json_u32(cJSON *item, uint32_t *out)
{
    if (!cJSON_IsNumber(item) || !out) {
        return false;
    }
    double value = item->valuedouble;
    if (value < 0 || value > UINT32_MAX) {
        return false;
    }
    uint32_t parsed = (uint32_t)value;
    if ((double)parsed != value) {
        return false;
    }
    *out = parsed;
    return true;
}

static void mqtt_free_payload_json(cJSON *root, char *json)
{
    cJSON_Delete(root);
    free(json);
}

static void mqtt_publish_result_code(int code, const char *path, uint32_t tick)
{
    char *result = mqtt_build_result_json(code, path, tick);
    if (!result) {
        return;
    }
    mqtt_publish_result_payload(result, (int)strlen(result), path);
    free(result);
}

static bool mqtt_parse_command_payload(const char *payload, int payload_len, char **json_out, mqtt_cmd_request_t *req)
{
    char *json = NULL;
    cJSON *root = NULL;

    if (!payload || payload_len <= 0 || !json_out || !req) {
        return false;
    }

    memset(req, 0, sizeof(*req));

    json = (char *)malloc((size_t)payload_len + 1);
    if (!json) {
        return false;
    }
    memcpy(json, payload, (size_t)payload_len);
    json[payload_len] = '\0';

    root = cJSON_Parse(json);
    if (!root) {
        free(json);
        return false;
    }

    req->root = root;
    req->cmd = cJSON_GetObjectItem(root, "cmd");
    req->duid = cJSON_GetObjectItem(root, "duid");
    req->token = cJSON_GetObjectItem(root, "token");
    req->tick = cJSON_GetObjectItem(root, "tick");
    req->param = cJSON_GetObjectItem(root, "param");
    req->tick_valid = mqtt_json_u32(req->tick, &req->req_tick);
    *json_out = json;
    return true;
}

static bool mqtt_validate_command_name(const mqtt_cmd_request_t *req)
{
    return req && cJSON_IsString(req->cmd) && req->cmd->valuestring && req->cmd->valuestring[0] != '\0';
}

static bool mqtt_handle_builtin_command(const mqtt_cmd_request_t *req)
{
    const char *path = req->cmd->valuestring;

    /* Some commands are answered entirely inside MQTT and should never go
     * through tcp_handler business execution. */
    if (strcmp(path, "/api/v1/heart") == 0) {
        return true;
    }

    if (strcmp(path, "/api/v1/tick_get") == 0 ||
        strcmp(path, "/mqtt/user/bind") == 0 ||
        strcmp(path, "/mqtt/user/unbind") == 0) {
        mqtt_publish_result_code(ERR_OK, path, (uint32_t)now_ms());
        return true;
    }

    return false;
}

static bool mqtt_validate_command_fields(const mqtt_cmd_request_t *req)
{
    return req && cJSON_IsString(req->duid) && req->duid->valuestring &&
           cJSON_IsString(req->token) && req->token->valuestring &&
           req->tick_valid;
}

static int mqtt_validate_command_auth(const mqtt_cmd_request_t *req)
{
    char *local_duid = nvs_config_get_string(NVS_CONFIG_DUID);
    char *secret_key = NULL;
    char expected_token[65] = {0};
    int token_rc = -999;
    int result = ERR_OK;

    /* MQTT commands must target this exact device instance. */
    if (!local_duid || strcmp(req->duid->valuestring, local_duid) != 0) {
        ESP_LOGW(TAG, "command rejected: duid mismatch");
        result = ERR_PACKET_INVALID;
        goto cleanup;
    }

    secret_key = nvs_config_get_string(NVS_CONFIG_SECRET_KEY);
    if (secret_key) {
        token_rc = create_token(secret_key,
                                req->duid->valuestring,
                                req->cmd->valuestring,
                                req->req_tick,
                                expected_token,
                                sizeof(expected_token));
    }
    /* Token is derived from the persisted secret and the command tuple, matching
     * the HTTP control plane validation rules. */
    if (!secret_key || token_rc != 0 || strcmp(req->token->valuestring, expected_token) != 0) {
        ESP_LOGW(TAG,
                 "command rejected: secret key invalid secret_key_present=%d token_rc=%d",
                 secret_key ? 1 : 0,
                 token_rc);
        result = ERR_SECRET_KEY_INVALID;
    }

cleanup:
    free(secret_key);
    free(local_duid);
    return result;
}

static bool mqtt_handle_duplicate_command(const mqtt_cmd_request_t *req, uint64_t now)
{
    char result[MQTT_CMD_RESULT_CACHE_LEN] = {0};
    int result_len = 0;
    mqtt_cmd_dedup_entry_t *dup = NULL;

    if (!mqtt_cmd_state_lock(pdMS_TO_TICKS(MQTT_LOCK_TIMEOUT_MS))) {
        ESP_LOGW(TAG, "dedup find lock timeout cmd=%s tick=%" PRIu32, req->cmd->valuestring, req->req_tick);
        return false;
    }
    dup = mqtt_find_dedup_entry(req->duid->valuestring, req->cmd->valuestring, req->req_tick, now);
    if (!dup) {
        mqtt_cmd_state_unlock();
        return false;
    }
    if (dup->result_len > 0) {
        result_len = dup->result_len;
        if (result_len >= MQTT_CMD_RESULT_CACHE_LEN) {
            result_len = MQTT_CMD_RESULT_CACHE_LEN - 1;
        }
        memcpy(result, dup->result, (size_t)result_len);
        result[result_len] = '\0';
    }
    mqtt_cmd_state_unlock();

    /* Duplicate commands are acknowledged with the cached result instead of being
     * executed again. This keeps MQTT retransmission/replay from re-running actions. */
    s_rt->duplicate_cmd_count++;
    ESP_LOGW(TAG, "duplicate cmd ignored cmd=%s tick=%" PRIu32, req->cmd->valuestring, req->req_tick);
    if (result_len > 0) {
        mqtt_publish_result_payload(result, result_len, req->cmd->valuestring);
    } else {
        mqtt_publish_result_code(ERR_OK, req->cmd->valuestring, req->req_tick);
    }
    return true;
}

static bool mqtt_fill_body(char *body, size_t body_len, cJSON *param, const char *path)
{
    int written = 0;

    if (!body || body_len == 0) {
        return false;
    }

    if (!param) {
        written = snprintf(body, body_len, "null");
        return written >= 0 && (size_t)written < body_len;
    }

    if (cJSON_IsString(param) && param->valuestring) {
        written = snprintf(body, body_len, "%s", param->valuestring);
        if (written >= 0 && (size_t)written >= body_len) {
            ESP_LOGW(TAG, "cmd body truncated path=%s len=%d limit=%u", path ? path : "", written, (unsigned)body_len);
        }
        return written >= 0 && (size_t)written < body_len;
    }

    char *param_json = cJSON_PrintUnformatted(param);
    if (!param_json) {
        return false;
    }
    written = snprintf(body, body_len, "%s", param_json);
    if (written >= 0 && (size_t)written >= body_len) {
        ESP_LOGW(TAG, "cmd body truncated path=%s len=%d limit=%u", path ? path : "", written, (unsigned)body_len);
    }
    free(param_json);
    return written >= 0 && (size_t)written < body_len;
}

static void mqtt_execute_work_item(const mqtt_cmd_work_item_t *item)
{
    /* Business command execution is still delegated to tcp_handler so MQTT and local
     * command paths share one implementation. MQTT only handles ingress/auth/dedup. */
    tcp_handler_request_t tcp_req = {0};
    uint64_t start_ms = now_ms();
    uint64_t queue_delay_ms = start_ms >= item->enqueue_ms ? start_ms - item->enqueue_ms : 0;

    tcp_req.type = TH_TYPE_LOCAL;
    tcp_req.tick = item->tick;
    snprintf(tcp_req.method, sizeof(tcp_req.method), "mqtt");
    snprintf(tcp_req.path, sizeof(tcp_req.path), "%s", item->cmd);
    snprintf(tcp_req.body, sizeof(tcp_req.body), "%s", item->body);

    ESP_LOGI(TAG, "cmd worker start cmd=%s tick=%" PRIu32 " queue_delay=%" PRIu64 "ms body_len=%u",
             item->cmd,
             item->tick,
             queue_delay_ms,
             (unsigned)strlen(item->body));

    tcpHandlerResult_t R = tcpHandlerDoFunc(&tcp_req);
    uint64_t elapsed_ms = now_ms() - start_ms;
    if (R.Result && R.Size > 0) {
        if (!mqtt_generation_current(item->generation)) {
            ESP_LOGW(TAG,
                     "cmd worker stale result drop cmd=%s tick=%" PRIu32 " item_generation=%" PRIu32 " current_generation=%" PRIu32,
                     item->cmd,
                     item->tick,
                     item->generation,
                     (uint32_t)s_generation);
            free(R.Result);
            return;
        }
        mqtt_publish_result_payload(R.Result, (int)R.Size, tcp_req.path);
        mqtt_store_dedup_entry(item->duid, item->cmd, item->tick, R.Result, (int)R.Size, start_ms);
        ESP_LOGI(TAG, "cmd worker done cmd=%s tick=%" PRIu32 " elapsed=%" PRIu64 "ms result_len=%u",
                 item->cmd,
                 item->tick,
                 elapsed_ms,
                 (unsigned)R.Size);
        free(R.Result);
    } else {
        char *result = mqtt_build_result_json(ERR_INVALID_PARAM, tcp_req.path, tcp_req.tick);
        if (!result) {
            return;
        }
        if (!mqtt_generation_current(item->generation)) {
            ESP_LOGW(TAG,
                     "cmd worker stale empty-result drop cmd=%s tick=%" PRIu32 " item_generation=%" PRIu32 " current_generation=%" PRIu32,
                     item->cmd,
                     item->tick,
                     item->generation,
                     (uint32_t)s_generation);
            free(result);
            return;
        }
        mqtt_publish_result_payload(result, (int)strlen(result), tcp_req.path);
        mqtt_store_dedup_entry(item->duid, item->cmd, item->tick, result, (int)strlen(result), start_ms);
        ESP_LOGW(TAG, "cmd worker empty result cmd=%s tick=%" PRIu32 " elapsed=%" PRIu64 "ms",
                 item->cmd,
                 item->tick,
                 elapsed_ms);
        free(result);
    }
}

static void mqtt_cmd_worker(void *arg)
{
    (void)arg;
    mqtt_cmd_work_item_t item = {0};

    while (1) {
        if (xQueueReceive(s_cmd_queue, &item, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (s_shutting_down) {
            ESP_LOGW(TAG, "cmd worker drop during shutdown cmd=%s tick=%" PRIu32, item.cmd, item.tick);
            continue;
        }
        if (!mqtt_generation_current(item.generation)) {
            ESP_LOGW(TAG,
                     "cmd worker drop stale item cmd=%s tick=%" PRIu32 " item_generation=%" PRIu32 " current_generation=%" PRIu32,
                     item.cmd,
                     item.tick,
                     item.generation,
                     (uint32_t)s_generation);
            continue;
        }
        mqtt_execute_work_item(&item);
    }
}

static int mqtt_cmd_worker_ensure(void)
{
    if (!s_cmd_state_lock) {
        s_cmd_state_lock = xSemaphoreCreateMutex();
        if (!s_cmd_state_lock) {
            ESP_LOGE(TAG, "cmd state lock create failed");
            return -1;
        }
    }

    if (!s_cmd_queue) {
        s_cmd_queue = xQueueCreateWithCaps(MQTT_CMD_QUEUE_LEN, sizeof(mqtt_cmd_work_item_t), MALLOC_CAP_SPIRAM);
        if (!s_cmd_queue) {
            ESP_LOGW(TAG, "cmd queue create with PSRAM failed, fallback to internal RAM");
            s_cmd_queue = xQueueCreate(MQTT_CMD_QUEUE_LEN, sizeof(mqtt_cmd_work_item_t));
            if (!s_cmd_queue) {
                ESP_LOGE(TAG, "cmd queue create failed");
                return -1;
            }
        }
    }

    if (!s_cmd_worker_task) {
        BaseType_t rc = xTaskCreateWithCaps(mqtt_cmd_worker,
                                            "mqtt_cmd_worker",
                                            MQTT_CMD_WORKER_STACK,
                                            NULL,
                                            tskIDLE_PRIORITY + 4,
                                            &s_cmd_worker_task,
                                            MALLOC_CAP_SPIRAM);
        if (rc != pdPASS) {
            ESP_LOGW(TAG, "cmd worker create with PSRAM failed, fallback to internal RAM");
            rc = xTaskCreate(mqtt_cmd_worker,
                             "mqtt_cmd_worker",
                             MQTT_CMD_WORKER_STACK,
                             NULL,
                             tskIDLE_PRIORITY + 4,
                             &s_cmd_worker_task);
        }
        if (rc != pdPASS) {
            ESP_LOGE(TAG, "cmd worker create failed");
            return -1;
        }
        ESP_LOGI(TAG, "cmd worker started queue_len=%d", MQTT_CMD_QUEUE_LEN);
    }
    return 0;
}

static bool mqtt_enqueue_command(const mqtt_cmd_request_t *req, uint64_t now)
{
    mqtt_cmd_work_item_t item = {0};

    if (!req || mqtt_cmd_worker_ensure() != 0) {
        return false;
    }

    snprintf(item.duid, sizeof(item.duid), "%s", req->duid->valuestring);
    snprintf(item.cmd, sizeof(item.cmd), "%s", req->cmd->valuestring);
    item.tick = req->req_tick;
    item.generation = (uint32_t)s_generation;
    item.enqueue_ms = now;
    if (!mqtt_fill_body(item.body, sizeof(item.body), req->param, item.cmd)) {
        ESP_LOGW(TAG, "cmd enqueue body invalid cmd=%s tick=%" PRIu32, item.cmd, item.tick);
        return false;
    }

    if (xQueueSend(s_cmd_queue, &item, pdMS_TO_TICKS(MQTT_CMD_QUEUE_SEND_TIMEOUT_MS)) != pdTRUE) {
        ESP_LOGW(TAG, "cmd queue full cmd=%s tick=%" PRIu32, item.cmd, item.tick);
        return false;
    }

    ESP_LOGI(TAG, "cmd queued cmd=%s tick=%" PRIu32 " body_len=%u",
             item.cmd,
             item.tick,
             (unsigned)strlen(item.body));
    return true;
}

static void mqtt_handle_command_payload(const char *payload, int payload_len)
{
    char *json = NULL;
    mqtt_cmd_request_t req = {0};
    uint64_t now = 0;
    int auth_err = ERR_OK;

    if (!s_rt || !payload || payload_len <= 0) {
        return;
    }

    /* Command pipeline:
     * parse -> built-in fast path -> field validation -> auth -> dedup -> execute */
    if (!mqtt_parse_command_payload(payload, payload_len, &json, &req)) {
        return;
    }

    if (!mqtt_validate_command_name(&req)) {
        mqtt_publish_result_code(ERR_PACKET_INVALID, "", (uint32_t)now_ms());
        mqtt_free_payload_json(req.root, json);
        return;
    }

    if (mqtt_handle_builtin_command(&req)) {
        mqtt_free_payload_json(req.root, json);
        return;
    }

    if (!mqtt_validate_command_fields(&req)) {
        mqtt_publish_result_code(ERR_PACKET_INVALID, req.cmd->valuestring, req.req_tick);
        mqtt_free_payload_json(req.root, json);
        return;
    }

    auth_err = mqtt_validate_command_auth(&req);
    if (auth_err != ERR_OK) {
        mqtt_publish_result_code(auth_err, req.cmd->valuestring, req.req_tick);
        mqtt_free_payload_json(req.root, json);
        return;
    }

    now = now_ms();
    if (mqtt_handle_duplicate_command(&req, now)) {
        mqtt_free_payload_json(req.root, json);
        return;
    }

    ESP_LOGI(TAG, "cmd received cmd=%s tick=%" PRIu32, req.cmd->valuestring, req.req_tick);
    if (!mqtt_enqueue_command(&req, now)) {
        mqtt_publish_result_code(ERR_BUSY, req.cmd->valuestring, req.req_tick);
        mqtt_free_payload_json(req.root, json);
        return;
    }
    (void)http_set_task_short_heart();
    mqtt_free_payload_json(req.root, json);
}

static void mqtt_copy_topics(char dst[MQTT_MAX_TOPICS][MQTT_TOPIC_MAX_LEN],
                             uint8_t *dst_count,
                             const char *const *src,
                             uint8_t src_count)
{
    uint8_t limit = src_count > MQTT_MAX_TOPICS ? MQTT_MAX_TOPICS : src_count;
    *dst_count = 0;
    for (uint8_t i = 0; i < limit; i++) {
        if (!src[i] || src[i][0] == '\0') {
            continue;
        }
        snprintf(dst[*dst_count], MQTT_TOPIC_MAX_LEN, "%s", src[i]);
        (*dst_count)++;
    }
}

static void mqtt_handle_before_connect_event(void)
{
    mqtt_set_status(MQTT_STATUS_CONNECTING);
    mqtt_log_heap_diag("before_connect");
    ESP_LOGI(TAG, "before connect pub=%u sub=%u",
             s_rt->conn.topics.pub_topic_num,
             s_rt->conn.topics.sub_topic_num);
}

static void mqtt_handle_connected_event(void)
{
    mqtt_set_status(MQTT_STATUS_ONLINE);
    s_last_rx_ms = now_ms();

    /* Subscribe only after the session is fully connected; topic config is a cached
     * snapshot from the most recent HTTP login. */
    mqtt_log_heap_diag("connected");
    ESP_LOGI(TAG, "connected");
    for (uint8_t i = 0; i < s_rt->conn.topics.sub_topic_num; i++) {
        int msg_id = esp_mqtt_client_subscribe(s_rt->client, s_rt->conn.topics.sub_topics[i], 1);
        ESP_LOGI(TAG, "subscribed msg_id=%d", msg_id);
    }
}

static void mqtt_handle_disconnected_event(void)
{
    mqtt_set_status(MQTT_STATUS_OFFLINE);
    mqtt_log_heap_diag("disconnected");
    ESP_LOGW(TAG, "disconnected");
}

static void mqtt_handle_error_event(const esp_mqtt_error_codes_t *eh)
{
    mqtt_set_status(MQTT_STATUS_OFFLINE);
    if (eh) {
        if (s_rt) {
            s_rt->last_error_type = eh->error_type;
            s_rt->last_disconnect_errno = eh->esp_transport_sock_errno;
        }
        ESP_LOGW(TAG,
                 "event error: type=%d tls_last_esp=0x%x tls_stack=0x%x sock_errno=%d conn_ret=0x%x",
                 eh->error_type,
                 (unsigned int)eh->esp_tls_last_esp_err,
                 (unsigned int)eh->esp_tls_stack_err,
                 eh->esp_transport_sock_errno,
                 (unsigned int)eh->connect_return_code);
        mqtt_log_heap_diag("error");
    } else {
        ESP_LOGW(TAG, "event error (no details)");
        mqtt_log_heap_diag("error_no_details");
    }
}

static void mqtt_handle_data_event(esp_mqtt_event_handle_t event)
{
    if (s_shutting_down) {
        return;
    }

    /* Any inbound broker data marks the session active, even if the payload is not
     * a command we care about. */
    s_last_rx_ms = now_ms();
    ESP_LOGI(TAG, "data received topic_len=%d payload_len=%d", event->topic_len, event->data_len);
    if (contains_heart_cmd(event->data, event->data_len)) {
        ESP_LOGI(TAG, "server heart received");
    }
    mqtt_handle_command_payload(event->data, event->data_len);
}

static void mqtt_event_handler(void *handler_args,
                               esp_event_base_t base,
                               int32_t event_id,
                               void *event_data)
{
    (void)handler_args;
    (void)base;
    esp_mqtt_event_handle_t event = event_data;
    if (!s_rt || !event) {
        return;
    }
    if (event->client != s_rt->client) {
        ESP_LOGW(TAG, "ignore stale event id=%" PRId32 " event_client=%p active_client=%p",
                 event_id,
                 (void *)event->client,
                 (void *)s_rt->client);
        return;
    }

    switch ((esp_mqtt_event_id_t)event_id) {
        case MQTT_EVENT_BEFORE_CONNECT:
            mqtt_handle_before_connect_event();
            break;
        case MQTT_EVENT_CONNECTED:
            mqtt_handle_connected_event();
            break;
        case MQTT_EVENT_DISCONNECTED:
            mqtt_handle_disconnected_event();
            break;
        case MQTT_EVENT_ERROR:
            mqtt_handle_error_event(event->error_handle);
            break;
        case MQTT_EVENT_DATA:
            mqtt_handle_data_event(event);
            break;
        default:
            break;
    }
}

int mqtt_client_init(const char *host,
                     int port,
                     const char *user,
                     const char *passwd,
                     const char *const *pub_topics,
                     uint8_t pub_topic_num,
                     const char *const *sub_topics,
                     uint8_t sub_topic_num,
                     const char *ca_cert_pem)
{
    if (!host || host[0] == '\0' || port <= 0) {
        return -1;
    }

    if (mqtt_runtime_ensure() != 0) {
        return -1;
    }

    if (!s_lock) {
        s_lock = xSemaphoreCreateMutex();
        if (!s_lock) {
            return -1;
        }
    }
    if (mqtt_cmd_worker_ensure() != 0) {
        return -1;
    }

    if (!mqtt_lock(pdMS_TO_TICKS(MQTT_INIT_LOCK_TIMEOUT_MS))) {
        ESP_LOGW(TAG, "init lock timeout");
        return -1;
    }
    s_shutting_down = true;
    mqtt_generation_next("init");
    mqtt_cmd_queue_reset("init");
    mqtt_cmd_dedup_reset("init");

    /* Init is idempotent at module level: existing client is destroyed first, then a
     * new session is created from the latest HTTP-provided connection config. */
    if (s_rt->client) {
        esp_mqtt_client_stop(s_rt->client);
        esp_mqtt_client_destroy(s_rt->client);
        s_rt->client = NULL;
    }

    mqtt_free_ca_cert();
    memset(&s_rt->conn, 0, sizeof(s_rt->conn));
    s_last_rx_ms = 0;
    s_connecting_since_ms = 0;
    if (pub_topics && pub_topic_num > 0) {
        mqtt_copy_topics(s_rt->conn.topics.pub_topics, &s_rt->conn.topics.pub_topic_num, pub_topics, pub_topic_num);
    }
    if (sub_topics && sub_topic_num > 0) {
        mqtt_copy_topics(s_rt->conn.topics.sub_topics, &s_rt->conn.topics.sub_topic_num, sub_topics, sub_topic_num);
    }

    if (user) {
        snprintf(s_rt->conn.user, sizeof(s_rt->conn.user), "%s", user);
    }
    if (passwd) {
        snprintf(s_rt->conn.passwd, sizeof(s_rt->conn.passwd), "%s", passwd);
    }
    if (ca_cert_pem && ca_cert_pem[0] != '\0') {
        size_t cert_len = strlen(ca_cert_pem);
        if (cert_len <= MQTT_CA_CERT_MAX_LEN) {
            s_rt->conn.ca_cert_pem = (char *)heap_caps_malloc(cert_len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (s_rt->conn.ca_cert_pem) {
                memcpy(s_rt->conn.ca_cert_pem, ca_cert_pem, cert_len + 1);
            } else {
                ESP_LOGW(TAG, "alloc server-provided MQTT CA failed, fallback to CA bundle");
            }
        } else {
            ESP_LOGW(TAG, "server-provided MQTT CA too large (%u), fallback to CA bundle", (unsigned int)cert_len);
        }
    }

    /* Login may provide either a raw host or a prebuilt URI. Normalize to URI once
     * here so the rest of the module only deals with one representation. */
    if (strstr(host, "://")) {
        snprintf(s_rt->conn.uri, sizeof(s_rt->conn.uri), "%s", host);
    } else {
        const char *scheme = (port == 8883) ? "mqtts" : "mqtt";
        snprintf(s_rt->conn.uri, sizeof(s_rt->conn.uri), "%s://%s", scheme, host);
    }

    bool use_tls = (strncasecmp(s_rt->conn.uri, "mqtts://", 8) == 0);
    bool have_ca = false;
    uint8_t default_mac[6] = {0};
    if (esp_efuse_mac_get_default(default_mac) == ESP_OK) {
        snprintf(s_rt->conn.client_id,
                 sizeof(s_rt->conn.client_id),
                 "%02X%02X%02X%02X%02X%02X",
                 default_mac[0],
                 default_mac[1],
                 default_mac[2],
                 default_mac[3],
                 default_mac[4],
                 default_mac[5]);
    } else {
        ESP_LOGW(TAG, "failed to read default MAC for mqtt client_id, using ESP-IDF default");
    }

    esp_mqtt_client_config_t cfg = {
        .broker.address.uri = s_rt->conn.uri,
        .broker.address.port = (uint32_t)port,
        .credentials.client_id = s_rt->conn.client_id[0] ? s_rt->conn.client_id : NULL,
        .credentials.username = s_rt->conn.user[0] ? s_rt->conn.user : NULL,
        .credentials.authentication.password = s_rt->conn.passwd[0] ? s_rt->conn.passwd : NULL,
        /* Keepalive must tolerate weak Wi-Fi jitter; HTTP recovery owns the
         * slower reconnect/login fallback if MQTT remains unhealthy. */
        .session.keepalive = MQTT_KEEPALIVE_S,
        /* Transport-level failures should reconnect at MQTT layer first.
         * HTTP recovery remains the slower fallback if MQTT cannot recover. */
        .network.reconnect_timeout_ms = MQTT_RECONNECT_TIMEOUT_MS,
        .network.disable_auto_reconnect = false,
    };

    if (use_tls) {
        if (s_rt->conn.ca_cert_pem) {
            cfg.broker.verification.certificate = s_rt->conn.ca_cert_pem;
            cfg.broker.verification.certificate_len = strlen(s_rt->conn.ca_cert_pem) + 1;
            have_ca = true;
            ESP_LOGI(TAG, "TLS trust: using server-provided MQTT CA");
        }
#ifdef CONFIG_MBEDTLS_CERTIFICATE_BUNDLE
        if (!have_ca) {
            cfg.broker.verification.crt_bundle_attach = esp_crt_bundle_attach;
            have_ca = true;
            ESP_LOGI(TAG, "TLS trust: using CA certificate bundle");
        }
#endif
        if (have_ca) {
            cfg.broker.verification.skip_cert_common_name_check = true;
        } else {
            ESP_LOGW(TAG, "TLS trust: NO trust anchor configured for MQTT");
        }
    }

    mqtt_log_heap_diag("before_init");

    s_rt->client = esp_mqtt_client_init(&cfg);
    if (!s_rt->client) {
        mqtt_set_status(MQTT_STATUS_OFFLINE);
        mqtt_free_ca_cert();
        mqtt_unlock();
        return -1;
    }

    esp_mqtt_client_register_event(s_rt->client, ESP_EVENT_ANY_ID, mqtt_event_handler, NULL);

    esp_err_t err = esp_mqtt_client_start(s_rt->client);
    if (err != ESP_OK) {
        esp_mqtt_client_destroy(s_rt->client);
        s_rt->client = NULL;
        mqtt_set_status(MQTT_STATUS_OFFLINE);
        mqtt_free_ca_cert();
        mqtt_unlock();
        return -1;
    }

    mqtt_set_status(MQTT_STATUS_CONNECTING);
    s_shutting_down = false;
    ESP_LOGI(TAG, "init port=%d tls=%d pub=%u sub=%u",
             port, use_tls ? 1 : 0, s_rt->conn.topics.pub_topic_num, s_rt->conn.topics.sub_topic_num);
    mqtt_unlock();
    return 0;
}

void mqtt_client_deinit(void)
{
    if (!s_rt) {
        return;
    }
    s_shutting_down = true;
    mqtt_generation_next("deinit");
    mqtt_cmd_queue_reset("deinit");
    mqtt_cmd_dedup_reset("deinit");
    if (!s_lock) {
        mqtt_set_status(MQTT_STATUS_OFFLINE);
        return;
    }
    if (!mqtt_lock(pdMS_TO_TICKS(MQTT_DEINIT_LOCK_TIMEOUT_MS))) {
        ESP_LOGW(TAG,
                 "deinit lock timeout, mqtt client may still be alive client=%d status=%d",
                 s_rt->client ? 1 : 0,
                 (int)s_status);
        mqtt_set_status(MQTT_STATUS_OFFLINE);
        return;
    }
    if (s_rt->client) {
        esp_mqtt_client_stop(s_rt->client);
        esp_mqtt_client_destroy(s_rt->client);
        s_rt->client = NULL;
    }
    mqtt_free_ca_cert();
    /* Keep auth/URI snapshot harmlessly in memory; clearing topics is enough to make
     * accidental publish/subscribe reuse impossible after deinit. */
    memset(&s_rt->conn.topics, 0, sizeof(s_rt->conn.topics));
    mqtt_set_status(MQTT_STATUS_OFFLINE);
    ESP_LOGI(TAG, "deinit complete");
    mqtt_unlock();
}

int mqtt_client_publish(const char *topic, const char *payload, int qos, bool retain)
{
    if (!s_rt) {
        return -1;
    }
    if (s_shutting_down || !topic || topic[0] == '\0' || !payload) {
        return -1;
    }
    if (!mqtt_lock(pdMS_TO_TICKS(MQTT_LOCK_TIMEOUT_MS))) {
        ESP_LOGW(TAG, "publish lock timeout topic=%s", topic);
        mqtt_log_heap_diag("publish_lock_timeout");
        return -1;
    }
    if (!s_rt->client) {
        mqtt_unlock();
        return -1;
    }
    int msg_id = esp_mqtt_client_publish(s_rt->client, topic, payload, 0, qos, retain ? 1 : 0);
    mqtt_unlock();
    if (msg_id < 0) {
        mqtt_log_heap_diag("publish_failed");
    }
    return (msg_id >= 0) ? 0 : -1;
}

mqtt_status_e mqtt_client_get_status(void)
{
    return s_status;
}

mqtt_health_e mqtt_client_get_health(void)
{
    /* Health is intentionally simple:
     * - OFFLINE: no usable session
     * - ONLINE_ACTIVE: connected and recently received broker data
     * - ONLINE_IDLE: connected but quiet */
    if (s_status != MQTT_STATUS_ONLINE) {
        return MQTT_HEALTH_OFFLINE;
    }

    uint64_t last_rx_ms = s_last_rx_ms;
    uint64_t now = now_ms();
    if (last_rx_ms > 0 && now >= last_rx_ms && (now - last_rx_ms) <= MQTT_ACTIVE_WINDOW_MS) {
        return MQTT_HEALTH_ONLINE_ACTIVE;
    }

    return MQTT_HEALTH_ONLINE_IDLE;
}

bool mqtt_client_is_alive(void)
{
    return mqtt_client_get_health() != MQTT_HEALTH_OFFLINE;
}

uint64_t mqtt_client_get_last_rx_ms(void)
{
    return s_last_rx_ms;
}

bool mqtt_client_get_diagnostics(mqtt_client_diagnostics_t *out)
{
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    out->status = s_status;
    out->health = mqtt_client_get_health();
    out->keepalive_s = MQTT_KEEPALIVE_S;
    out->reconnect_ms = MQTT_RECONNECT_TIMEOUT_MS;
    out->last_rx_ms = s_last_rx_ms;
    if (!s_rt || !s_lock) {
        return false;
    }
    if (!mqtt_lock(pdMS_TO_TICKS(100))) {
        return false;
    }
    out->status = s_status;
    out->health = mqtt_client_get_health();
    snprintf(out->client_id, sizeof(out->client_id), "%s", s_rt->conn.client_id);
    out->pub_topic_num = s_rt->conn.topics.pub_topic_num;
    out->sub_topic_num = s_rt->conn.topics.sub_topic_num;
    for (uint8_t i = 0; i < s_rt->conn.topics.pub_topic_num && i < MQTT_DIAG_MAX_TOPICS; i++) {
        snprintf(out->pub_topics[i], sizeof(out->pub_topics[i]), "%s", s_rt->conn.topics.pub_topics[i]);
    }
    for (uint8_t i = 0; i < s_rt->conn.topics.sub_topic_num && i < MQTT_DIAG_MAX_TOPICS; i++) {
        snprintf(out->sub_topics[i], sizeof(out->sub_topics[i]), "%s", s_rt->conn.topics.sub_topics[i]);
    }
    out->last_disconnect_errno = s_rt->last_disconnect_errno;
    out->last_error_type = s_rt->last_error_type;
    out->duplicate_cmd_count = s_rt->duplicate_cmd_count;
    mqtt_unlock();
    return true;
}
