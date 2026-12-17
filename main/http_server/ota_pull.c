#include "ota_trust.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_ota_ops.h"
#include "esp_psram.h"
#include "esp_wifi.h"
#include "firmware_checksum.h"
#include "global_state.h"
#include "http_server.h"
#include "ota_pull.h"
#include "ota_release.h"
#include "yyjson_utils.h"

#define REPO "maelremrem/StarMiner"
#define METADATA_LIMIT (128 * 1024)
#define CHUNK 4096

typedef struct {
    const char *state;
    const char *message;
    int progress;
    bool active;
} pull_status_t;

static portMUX_TYPE lock = portMUX_INITIALIZER_UNLOCKED;
static pull_status_t status = {"idle", "", 0, false};
static atomic_bool synced;
static ota_release_t requested;

void ota_clock_synced(void)
{
    atomic_store(&synced, true);
}

static pull_status_t snapshot(void)
{
    portENTER_CRITICAL(&lock);
    pull_status_t result = status;
    portEXIT_CRITICAL(&lock);
    return result;
}

bool ota_pull_active(void)
{
    return snapshot().active;
}

static void report(const char *state, const char *message, int progress, bool active)
{
    portENTER_CRITICAL(&lock);
    status = (pull_status_t){state, message, progress, active};
    portEXIT_CRITICAL(&lock);
}

static esp_http_client_handle_t open_github(const char *url, bool asset)
{
    esp_http_client_config_t config = {
        .url = url,
        .user_agent = "StarMiner-OTA",
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 15000,
        .disable_auto_redirect = true,
        .buffer_size = CHUNK,
        .buffer_size_tx = CHUNK,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) return NULL;
    for (int attempt = 0; attempt < 2; attempt++) {
        if (esp_http_client_open(client, 0) != ESP_OK || esp_http_client_fetch_headers(client) < 0) break;
        int code = esp_http_client_get_status_code(client);
        if (code == 200) return client;
        char destination[128];
        if (!asset || attempt || (code != 302 && code != 307) ||
            esp_http_client_set_redirection(client) != ESP_OK ||
            esp_http_client_get_url(client, destination, sizeof(destination)) != ESP_OK ||
            !ota_release_cdn(destination)) break;
    }
    esp_http_client_cleanup(client);
    return NULL;
}

static uint32_t latest_size(uint32_t capacity)
{
    char *data = heap_caps_malloc(METADATA_LIMIT + YYJSON_PADDING_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!data) return 0;
    uint32_t size = 0;
    esp_http_client_handle_t client = open_github("https://api.github.com/repos/" REPO "/releases/latest", false);
    if (client) {
        int len = esp_http_client_read_response(client, data, METADATA_LIMIT);
        bool complete = esp_http_client_is_complete_data_received(client);
        esp_http_client_cleanup(client);
        if (complete && len > 0 && len < METADATA_LIMIT) {
            yyjson_doc *doc = yyjson_read_opts(data, len, YYJSON_READ_INSITU, yyjson_psram_alc(), NULL);
            size = ota_release_size(yyjson_doc_get_root(doc), &requested, capacity);
            yyjson_doc_free(doc);
        }
    }
    free(data);
    return size;
}

static const char *discard(const esp_partition_t *partition, const char *reason)
{
    if (esp_partition_erase_range(partition, 0, partition->erase_size) != ESP_OK)
        return "Cannot invalidate the rejected image. Do not activate the inactive partition.";
    return reason;
}

static const char *download(SystemModule *module, const esp_partition_t *partition, uint32_t size)
{
    char url[160];
    snprintf(url, sizeof(url), "https://github.com/" REPO "/releases/download/%s/esp-miner.bin", requested.tag);
    esp_http_client_handle_t client = open_github(url, true);
    if (!client) return "Cannot download esp-miner.bin from GitHub.";
    uint32_t written = 0;
    const char *error = "Firmware download failed or was incomplete.";
    char *buf = malloc(CHUNK);
    esp_ota_handle_t handle;
    int64_t length = esp_http_client_get_content_length(client);
    if (!buf || (length > 0 && length != size)) goto cleanup;
    if (esp_ota_begin(partition, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) {
        error = "Cannot open the inactive OTA partition.";
        goto cleanup;
    }
    int n;
    while ((n = esp_http_client_read(client, buf, CHUNK)) > 0) {
        if (n > size - written) goto abort;
        if (esp_ota_write(handle, buf, n) != ESP_OK) {
            error = "Cannot write firmware to flash.";
            goto abort;
        }
        written += n;
        int progress = written * 100 / size;
        snprintf(module->firmware_update_status, sizeof(module->firmware_update_status), "Download %d%%", progress);
        report("downloading", "Downloading firmware", progress, true);
    }
    if (n < 0 || written != size || !esp_http_client_is_complete_data_received(client)) goto abort;
    report("verifying", "Verifying firmware and SHA-256", 100, true);
    strcpy(module->firmware_update_status, "Verifying...");
    error = esp_ota_end(handle) == ESP_OK ? NULL : "ESP image validation failed.";
    goto cleanup;
abort:
    esp_ota_abort(handle);
cleanup:
    free(buf);
    esp_http_client_cleanup(client);
    return error && written ? discard(partition, error) : error;
}

static const char *install(SystemModule *module)
{
    const esp_partition_t *partition = esp_ota_get_next_update_partition(NULL);
    if (!partition) return "No inactive OTA partition.";
    uint32_t size = latest_size(partition->size);
    if (!size) return "Cannot confirm this stable release. Check GitHub access and refresh the release.";
    const char *error = download(module, partition, size);
    if (error) return error;
    esp_app_desc_t desc;
    if (esp_ota_get_partition_description(partition, &desc) != ESP_OK ||
        strncmp(desc.project_name, "esp-miner", sizeof(desc.project_name)) ||
        strncmp(desc.version, requested.tag, sizeof(desc.version))) return discard(partition, "Firmware project or version mismatch.");
    char sha[65];
    uint32_t image_size;
    if (firmware_checksum_partition(partition, sha, &image_size) != ESP_OK ||
        image_size != size || strcmp(sha, requested.digest + 7)) return discard(partition, "Firmware size or SHA-256 mismatch.");
    if (!ota_trust_check(partition,size)) return discard(partition,"Image signature rejected.");
    if (esp_ota_set_boot_partition(partition) != ESP_OK) return "Cannot activate the verified firmware.";
    return NULL;
}

static void pull_task(void *arg)
{
    SystemModule *module = arg;
    strcpy(module->firmware_update_filename, "esp-miner.bin");
    strcpy(module->firmware_update_status, "Checking GitHub");
    module->is_firmware_update = true;
    const char *error = install(module);
    if (error) {
        module->is_firmware_update = false;
        report("error", error, 0, false);
        vTaskDelete(NULL);
        return;
    }
    SYSTEM_reset_custom_www();
    strcpy(module->firmware_update_status, "Rebooting...");
    report("rebooting", "Firmware verified. Restarting...", 100, true);
    vTaskDelay(pdMS_TO_TICKS(3000));
    esp_restart();
}

esp_err_t GET_ota_pull(httpd_req_t *req)
{
    pull_status_t s = snapshot();
    char response[256];
    snprintf(response, sizeof(response), "{\"state\":\"%s\",\"message\":\"%s\",\"progress\":%d}", s.state, s.message, s.progress);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, response);
}

esp_err_t POST_ota_pull(httpd_req_t *req)
{
    GlobalState *g = httpd_get_global_user_ctx(req->handle);
    wifi_mode_t mode;
    if (esp_wifi_get_mode(&mode) != ESP_OK || mode != WIFI_MODE_STA || g->SYSTEM_MODULE.ap_enabled)
        return HTTP_send_json_error(req, "403 Forbidden", "Connect to Wi-Fi and disable the setup AP.");
    if (!g->DEVICE_CONFIG.board_version || strcmp(g->DEVICE_CONFIG.board_version, "601a") ||
        g->DEVICE_CONFIG.family.nominal_voltage != 12)
        return HTTP_send_json_error(req, "403 Forbidden", "GitHub updates require StarMiner 601a (12 V).");
    if (!atomic_load(&synced))
        return HTTP_send_json_error(req, "409 Conflict", "Enable Time Sync, restart and wait for NTP.");
    if (!esp_psram_is_initialized() || heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM) < 3 * METADATA_LIMIT)
        return HTTP_send_json_error(req, "503 Service Unavailable", "Insufficient free PSRAM.");
    char body[256], type[64];
    if (!req->content_len || req->content_len > sizeof(body) ||
        httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
        strcasecmp(type, "application/json"))
        return HTTP_send_json_error(req, "400 Bad Request", "Expected a JSON release request.");
    size_t offset = 0;
    while (offset < req->content_len) {
        int n = httpd_req_recv(req, body + offset, req->content_len - offset);
        if (n <= 0) return ESP_FAIL;
        offset += n;
    }
    yyjson_doc *doc = yyjson_read(body, offset, 0);
    bool valid = ota_release_request(yyjson_doc_get_root(doc), esp_app_get_description()->version, &requested);
    yyjson_doc_free(doc);
    if (!valid) return HTTP_send_json_error(req, "400 Bad Request", "Expected a newer stable release and SHA-256.");
    report("checking", "Checking the latest release", 0, true);
    if (xTaskCreate(pull_task, "ota_pull", 12288, &g->SYSTEM_MODULE, 3, NULL) != pdPASS) {
        report("error", "Insufficient memory.", 0, false);
        return HTTP_send_json_error(req, "503 Service Unavailable", "Cannot start OTA task.");
    }
    httpd_resp_set_status(req, "202 Accepted");
    return GET_ota_pull(req);
}
