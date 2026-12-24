/*
 * reset_button.c - the button for the factory reset, for a program instead of a finger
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
 * On the board, somebody holds the BOOT button for five seconds, and input.c calls
 * SYSTEM_factory_reset(). The emulator has no buttons, so a connection to port 1 does it here.
 * Like everything in this folder, it is in the test build only.
 */

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "system.h"

static void reset_button(void *unused)
{
    const struct sockaddr_in here = {.sin_family = AF_INET, .sin_port = htons(1), .sin_addr.s_addr = htonl(INADDR_ANY)};
    const int button = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (button >= 0 && bind(button, (const struct sockaddr *)&here, sizeof(here)) == 0 && listen(button, 1) == 0) {
        const int finger = accept(button, NULL, NULL);
        if (finger >= 0) {
            close(finger);
            ESP_LOGI("emulator", "somebody holds the button");
            SYSTEM_factory_reset(); // starts the firmware again at the end
        }
    }
    ESP_LOGE("emulator", "the button does not work");
    vTaskDelete(NULL);
}

void start_reset_button(void)
{
    xTaskCreate(reset_button, "reset_button", 4096, NULL, 5, NULL);
}
