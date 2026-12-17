#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "yyjson.h"

typedef struct {
    char tag[32];
    char digest[72];
} ota_release_t;

bool ota_release_request(yyjson_val *request, const char *running, ota_release_t *release);
uint32_t ota_release_size(yyjson_val *metadata, const ota_release_t *release, uint32_t capacity);
bool ota_release_cdn(const char *url);
