#pragma once

#include <stdbool.h>
#include "esp_http_server.h"

void ota_clock_synced(void);
bool ota_pull_active(void);
esp_err_t POST_ota_pull(httpd_req_t *req);
esp_err_t GET_ota_pull(httpd_req_t *req);
