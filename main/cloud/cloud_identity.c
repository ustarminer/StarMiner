/*
 * cloud_identity.c - the key of this miner, and what it remembers about the cloud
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
 * The idea is in cloud_identity.h.
 *
 * Why is this not in the settings of the firmware (nvs_config.c), like everything else? Because
 * everything in there can be read and changed through the web interface, and a factory reset clears
 * it by a list. A secret should not live in such a busy house. It has its own one: the namespace
 * "cloud_id" in the same flash partition.
 */

#include "cloud_identity.h"

#include <stdatomic.h>
#include <string.h>

#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include "nvs.h"
#include "nvs_config.h"

static const char *TAG = "cloud_identity";
static const char *const HOUSE = "cloud_id";

static struct {
    uint8_t secret[CLOUD_SECRET_LEN], fresh[CLOUD_SECRET_LEN];
    bool has_secret, has_fresh;
} s_key;

static atomic_bool s_reset; // a factory reset has begun, and it has the last word

/* ---- flash memory -------------------------------------------------------------------------- */

/*
 * A task whose stack is in the external memory must not touch the flash memory: while the flash is
 * busy, that stack cannot be reached. Our task is one of those. So the firmware has a worker for
 * such jobs, and nvs_config_run_sync hands them over and waits.
 */

typedef struct {
    bool on, pools;
    char developer[CLOUD_DEVELOPER_SIZE];
    uint8_t secret[CLOUD_SECRET_LEN];
    bool has_secret;
} stored_t;

static esp_err_t load_job(void *context)
{
    stored_t *stored = context;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(HOUSE, NVS_READONLY, &nvs);
    if (err != ESP_OK) return err; // also when the house was never built
    uint8_t yes = 0;
    stored->on = nvs_get_u8(nvs, "on", &yes) == ESP_OK && yes == 1;
    stored->pools = nvs_get_u8(nvs, "pools", &yes) == ESP_OK && yes == 1;
    size_t size = sizeof(stored->developer);
    if (nvs_get_str(nvs, "dev", stored->developer, &size) != ESP_OK) stored->developer[0] = '\0';
    size = sizeof(stored->secret);
    stored->has_secret = nvs_get_blob(nvs, "secret", stored->secret, &size) == ESP_OK && size == sizeof(stored->secret);
    nvs_close(nvs);
    return ESP_OK;
}

static stored_t s_nothing; // what a factory reset stores

static esp_err_t save_job(void *context)
{
    const stored_t *stored = context;
    // This is asked here and not before: the job may have waited in the queue while the reset began.
    if (atomic_load(&s_reset) && stored != &s_nothing) return ESP_ERR_INVALID_STATE;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(HOUSE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = nvs_set_u8(nvs, "on", stored->on ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_u8(nvs, "pools", stored->pools ? 1 : 0);
    if (err == ESP_OK) err = nvs_set_str(nvs, "dev", stored->developer);
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

/* `context` is the secret, or NULL to delete it. */
static esp_err_t secret_job(void *context)
{
    if (atomic_load(&s_reset)) return ESP_ERR_INVALID_STATE;
    nvs_handle_t nvs;
    esp_err_t err = nvs_open(HOUSE, NVS_READWRITE, &nvs);
    if (err != ESP_OK) return err;
    err = context ? nvs_set_blob(nvs, "secret", context, CLOUD_SECRET_LEN) : nvs_erase_key(nvs, "secret");
    if (err == ESP_ERR_NVS_NOT_FOUND) err = ESP_OK; // nothing there to delete
    if (err == ESP_OK) err = nvs_commit(nvs);
    nvs_close(nvs);
    return err;
}

static bool run(esp_err_t (*job)(void *), void *context, const char *what)
{
    const esp_err_t err = nvs_config_run_sync(job, context);
    if (err != ESP_OK) ESP_LOGE(TAG, "%s failed: %s", what, esp_err_to_name(err));
    return err == ESP_OK;
}

/*
 * What still has to be written. The flash memory can be full, or busy for a moment, and "disconnect"
 * has to be true after the next power cut, too. So nothing is given up after one try: the task asks
 * cloud_identity_is_unsaved() and comes back with cloud_identity_store().
 */
static struct {
    bool key, settings;
    stored_t stored; // the settings; the key is in s_key
} s_due;

bool cloud_identity_is_unsaved(void)
{
    return (s_due.key || s_due.settings) && !atomic_load(&s_reset);
}

bool cloud_identity_store(void)
{
    if (!cloud_identity_is_unsaved()) return true;
    if (s_due.key && run(secret_job, s_key.has_secret ? s_key.secret : NULL, "storing the key")) s_due.key = false;
    if (s_due.settings && run(save_job, &s_due.stored, "storing the settings")) s_due.settings = false;
    return !s_due.key && !s_due.settings;
}

/* ---- the rest ------------------------------------------------------------------------------ */

bool cloud_identity_load(bool *on, bool *pools, char developer[CLOUD_DEVELOPER_SIZE])
{
    static stored_t stored; // too much for a small stack
    memset(&stored, 0, sizeof(stored));
    const esp_err_t err = nvs_config_run_sync(load_job, &stored);
    const bool ok = err == ESP_OK || err == ESP_ERR_NVS_NOT_FOUND;
    if (!ok) ESP_LOGE(TAG, "cannot read what is stored: %s", esp_err_to_name(err));
    s_key.has_secret = stored.has_secret;
    memcpy(s_key.secret, stored.secret, sizeof(s_key.secret));
    *on = stored.on;
    *pools = stored.pools;
    strcpy(developer, stored.developer);
    mbedtls_platform_zeroize(&stored, sizeof(stored));
    return ok;
}

bool cloud_identity_key(const char *host, char key[CLOUD_KEY_SIZE])
{
    return s_key.has_secret && cloud_make_key(s_key.secret, host, key);
}

bool cloud_identity_new_key(const char *host, char key[CLOUD_KEY_SIZE])
{
    if (!s_key.has_fresh) {
        // Real random numbers, as long as the radio is on. And it is: the owner has just pressed a
        // button on the web page.
        esp_fill_random(s_key.fresh, sizeof(s_key.fresh));
        s_key.has_fresh = true;
    }
    return cloud_make_key(s_key.fresh, host, key);
}

bool cloud_identity_keep_new_key(void)
{
    if (!s_key.has_fresh) return false;
    memcpy(s_key.secret, s_key.fresh, sizeof(s_key.secret));
    s_key.has_secret = true;
    s_key.has_fresh = false;
    mbedtls_platform_zeroize(s_key.fresh, sizeof(s_key.fresh));
    s_due.key = true;
    return cloud_identity_store();
}

bool cloud_identity_forget_key(void)
{
    mbedtls_platform_zeroize(&s_key, sizeof(s_key));
    s_due.key = true;
    return cloud_identity_store();
}

bool cloud_identity_save(bool on, bool pools, const char *developer)
{
    s_due.stored.on = on;
    s_due.stored.pools = pools;
    strncpy(s_due.stored.developer, developer, sizeof(s_due.stored.developer) - 1);
    s_due.settings = true;
    return cloud_identity_store();
}

void cloud_identity_factory_reset(void)
{
    atomic_store(&s_reset, true); // first of all: from here on nobody else writes
    esp_err_t err = ESP_FAIL;
    for (int i = 0; i < 5 && err != ESP_OK; i++) {
        if (i) vTaskDelay(pdMS_TO_TICKS(100));
        err = nvs_config_run_sync(save_job, &s_nothing);
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "the factory reset failed: %s", esp_err_to_name(err));
}

bool cloud_identity_is_resetting(void)
{
    return atomic_load(&s_reset);
}
