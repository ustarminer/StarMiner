/*************************************************************************
 * Internal header for http_client: constants, types, logging
 ************************************************************************/

#ifndef HTTP_CLIENT_INTERNAL_H
#define HTTP_CLIENT_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include "esp_log.h"
#include "global_state.h"
#include "http_client.h"

#define LOG_HTTP_TAG "http_client"
#define LOG_HTTP_INFO(fmt, ...)  ESP_LOGI(LOG_HTTP_TAG, fmt, ##__VA_ARGS__)
#define LOG_HTTP_WARN(fmt, ...)  ESP_LOGW(LOG_HTTP_TAG, fmt, ##__VA_ARGS__)
#define LOG_HTTP_ERROR(fmt, ...) ESP_LOGE(LOG_HTTP_TAG, fmt, ##__VA_ARGS__)
#define LOG_HTTP_DEBUG(fmt, ...) ESP_LOGD(LOG_HTTP_TAG, fmt, ##__VA_ARGS__)

/* timing (ms) */
#define HTTP_MS(x) ((x))
#define LOGIN_RETRY_MS                 HTTP_MS(10*1000)
#define HEART_INTERVAL_MS              HTTP_MS(15*1000)
#define SHORT_HEART_INTERVAL_MS        HTTP_MS(5*1000)
#define LOGIN_SHORT_HEART_WINDOW_MS    HTTP_MS(30*1000)
#define LOGIN_UPDATE_DELAY_MS          HTTP_MS(15*1000)
#define CMD_SHORT_HEART_WINDOW_MS      HTTP_MS(18*1000)
#define UPDATE_INTERVAL_MS             HTTP_MS(10*60*1000)
#define MQTT_RECOVERY_TIMEOUT_MS       HTTP_MS(90*1000)
#define WIFI_READY_STABLE_MS           HTTP_MS(3000)
#define HTTP_FAKE_ONLINE_FAILURE_MS    HTTP_MS(30*60*1000)
#define WIFI_REINIT_COOLDOWN_MS        HTTP_MS(30*60*1000)
#define MQTT_TOPIC_MAX_LEN             128

#define HTTP_RECV_BUF_SZ 16384
#define MQTT_CA_CERT_MAX_LEN 4096

typedef struct {
    uint16_t port;
    uint8_t pub_topic_num;
    uint8_t sub_topic_num;
    /* MQTT server coordinates returned by register/login. */
    char ip[32];
    char user[32];
    char passwd[32];
    char *ca_cert_pem;
    size_t ca_cert_pem_len;
    /* Topic lists are copied from the latest login response and consumed by http_client_sm
     * when it asks mqtt_client to create a new connection. */
    char pub_topic[8][MQTT_TOPIC_MAX_LEN];
    char sub_topic[8][MQTT_TOPIC_MAX_LEN];
} mqtt_server_t;

typedef struct {
    char base_url[128];
    char *recv_buf; /* heap-allocated */
    GlobalState *global_state;
    /* Cached MQTT config produced by the latest successful login. */
    mqtt_server_t mqtt_s;

    /* HTTP cadence control. */
    uint64_t last_http_login_attempt_ms;
    uint64_t last_http_login_ms;
    uint64_t last_http_update_ms;
    uint64_t next_http_update_ms;
    uint64_t first_http_login_failure_ms;
    uint64_t last_wifi_reinit_ms;
    uint32_t last_http_elapsed_ms;
    uint32_t consecutive_http_failures;
    int last_http_code;
    int last_http_err;
    char last_http_operation[16];
    /* MQTT publish cadence is still owned by http_client_sm to avoid another task/timer
     * inside mqtt_client. */
    uint64_t last_mqtt_heart_publish_ms;

    /* "Healthy" means mqtt_client currently reports the session as alive.
     * The HTTP state machine uses this timestamp to decide when MQTT has stayed down
     * long enough that we should throw away HTTP state and return to login. */
    uint64_t last_mqtt_healthy_ms;

    /* Network readiness is intentionally delayed a few seconds after Wi-Fi reports connected,
     * so HTTP requests do not start while DHCP / route setup is still settling. */
    uint64_t net_ready_since_ms;

    /* Short heart window is a temporary faster heartbeat cadence after login or command
     * handling, used to make server-side liveness converge faster. */
    uint64_t short_heart_window_start_ms;
    uint32_t short_heart_window_duration_ms;

    /* This flag only means an HTTP request is in progress right now inside http_client_sm. */
    bool http_request_inflight;
    bool short_heart_window_enabled;

    /* Server can disable MQTT heart publishing explicitly. */
    bool mqtt_heart_flag;

    /* Config vs session are tracked separately:
     * - mqtt_config_ready: we have enough MQTT config from login to start MQTT
     * - http_login_valid: HTTP session/config is considered usable right now */
    bool mqtt_config_ready;
    bool http_login_valid;

    bool verify_tls;

    /* Once network drops we mark it once, tear HTTP/MQTT down once, then wait for Wi-Fi
     * to recover before allowing the normal login flow to resume. */
    bool network_loss_handled;
} http_sm_ctx_t;

HTTP_CLIENT_STATUS_E http_client_get_sm_status(void);

char *http_payload_build_register_or_login(void);
char *http_payload_build_update(void);
const char *http_payload_build_heart_or_static(char **owned_payload);
void http_payload_set_global_state(GlobalState *global_state);

#endif /* HTTP_CLIENT_INTERNAL_H */
