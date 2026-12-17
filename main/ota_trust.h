#pragma once
#include "esp_partition.h"
#include <stdbool.h>

// Provision the public key with tools/sign_ota.py before building a trusted image.
#define OTA_PUBLIC_HEX ""
bool ota_trust_enabled(void);
bool ota_trust_check(const esp_partition_t *partition, size_t received);
