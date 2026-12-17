#include "ota_trust.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/param.h>
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_image_format.h"
#include "psa/crypto.h"
#include "firmware_checksum.h"

#define HASH_CHUNK_SIZE 4096
#define SHA256_LEN 32

static const char *TAG = "firmware_checksum";

static char cached_sha256_hex[SHA256_LEN * 2 + 1] = {0};
static uint32_t cached_image_len = 0;

static esp_err_t compute_app_sha256(const esp_partition_t *partition, uint8_t digest[SHA256_LEN], uint32_t *image_len, bool include_signature)
{
    esp_partition_pos_t part_pos = {
        .offset = partition->address,
        .size = partition->size,
    };
    esp_image_metadata_t metadata;
    esp_err_t err = esp_image_get_metadata(&part_pos, &metadata);
    if (err != ESP_OK) {
        return err;
    }

    if (include_signature && ota_trust_enabled()) {
        if (metadata.image_len > partition->size - 64) return ESP_ERR_INVALID_SIZE;
        metadata.image_len += 64;
    }
    uint8_t *buf = malloc(HASH_CHUNK_SIZE);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }

    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    psa_status_t status = psa_hash_setup(&op, PSA_ALG_SHA_256);

    for (uint32_t offset = 0; status == PSA_SUCCESS && offset < metadata.image_len; offset += HASH_CHUNK_SIZE) {
        size_t len = MIN(HASH_CHUNK_SIZE, metadata.image_len - offset);
        err = esp_partition_read(partition, offset, buf, len);
        if (err != ESP_OK) {
            break;
        }
        status = psa_hash_update(&op, buf, len);
    }
    free(buf);

    if (err != ESP_OK || status != PSA_SUCCESS) {
        psa_hash_abort(&op);
        return err != ESP_OK ? err : ESP_FAIL;
    }

    size_t digest_len = 0;
    status = psa_hash_finish(&op, digest, SHA256_LEN, &digest_len);
    if (status != PSA_SUCCESS || digest_len != SHA256_LEN) {
        return ESP_FAIL;
    }

    *image_len = metadata.image_len;
    return ESP_OK;
}

esp_err_t firmware_checksum_partition(const esp_partition_t *partition, char hex[65], uint32_t *image_len)
{
    uint8_t digest[SHA256_LEN];
    esp_err_t err = compute_app_sha256(partition, digest, image_len, true);
    if (err != ESP_OK) return err;
    for (int i = 0; i < SHA256_LEN; i++) {
        snprintf(&hex[i * 2], 3, "%02x", digest[i]);
    }
    return ESP_OK;
}

esp_err_t firmware_checksum_get_running(const char **sha256_hex, uint32_t *image_len)
{
    if (sha256_hex == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    if (cached_sha256_hex[0] == '\0') {
        const esp_partition_t *running = esp_ota_get_running_partition();
        if (running == NULL) {
            return ESP_ERR_NOT_FOUND;
        }

        esp_err_t err = firmware_checksum_partition(running, cached_sha256_hex, &cached_image_len);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "Failed to hash running firmware: %s", esp_err_to_name(err));
            return err;
        }
    }

    *sha256_hex = cached_sha256_hex;
    if (image_len != NULL) {
        *image_len = cached_image_len;
    }
    return ESP_OK;
}

bool ota_trust_enabled(void)
{
    return sizeof(OTA_PUBLIC_HEX)>1;
}

bool ota_trust_check(const esp_partition_t *partition, size_t received)
{
    if (!ota_trust_enabled()) return true;
    if (!partition || sizeof(OTA_PUBLIC_HEX)!=131) return false;
    uint8_t public_key[65], sig[64], digest[SHA256_LEN];
    const char *pin=OTA_PUBLIC_HEX;
    for(size_t i=0;i<sizeof(public_key);i++) {
        if(sscanf(pin+2*i,"%2hhx",&public_key[i])!=1) return false;
    }
    uint32_t len=0;
    if (compute_app_sha256(partition,digest,&len,false)!=ESP_OK ||
        len>partition->size-sizeof(sig) || (received && received!=len+sizeof(sig)) ||
        esp_partition_read(partition,len,sig,sizeof(sig))!=ESP_OK) return false;
    psa_key_attributes_t a=PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&a,PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_usage_flags(&a,PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&a,PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_set_key_bits(&a,256);
    psa_key_id_t key=0;
    psa_status_t status=psa_import_key(&a,public_key,sizeof(public_key),&key);
    psa_reset_key_attributes(&a);
    if(status!=PSA_SUCCESS) return false;
    status=psa_verify_hash(key,PSA_ALG_ECDSA(PSA_ALG_SHA_256),digest,sizeof(digest),sig,sizeof(sig));
    psa_destroy_key(key);
    return status==PSA_SUCCESS;
}
