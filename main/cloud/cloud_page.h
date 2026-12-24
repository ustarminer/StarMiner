/*
 * cloud_page.h - the address /api/system/cloud on the web server of the miner
 *
 * Part of the StarMiner firmware, a modified version of ESP-Miner
 * (https://github.com/bitaxeorg/ESP-Miner).
 *
 * Copyright (C) 2026 StarMiner, https://github.com/ustarminer
 * Written by SatSmith, https://github.com/satsmith
 *
 * SPDX-License-Identifier: GPL-3.0-only
 * The text of the licence is in the file LICENSE.
 */

#ifndef CLOUD_PAGE_H
#define CLOUD_PAGE_H

#include "esp_err.h"
#include "esp_http_server.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Has to be called before the handlers with a wildcard are registered: the first match wins. */
esp_err_t cloud_page_register(httpd_handle_t server);

#ifdef __cplusplus
}
#endif

#endif /* CLOUD_PAGE_H */
