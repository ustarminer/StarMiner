/*
 * cloud_link.h - the connection to the StarMiner Cloud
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
 * How the files in this directory belong together:
 *
 *     cloud_page.c        the web page of the miner: what is going on, and the buttons
 *     cloud_miner.c       the rest of the firmware: reports, commands, settings
 *          |
 *          v
 *     cloud_link.c        one task and one connection; the only file that knows the network
 *       |      |     \
 *       v      v      v
 *     cloud_plan.c     when to connect, how long to wait, what to do with an answer
 *     cloud_protocol.c every text that comes in or goes out, and every check
 *     cloud_identity.c the key and the flash memory
 *
 * One task does everything. The web page, the Bluetooth service and the MQTT library only leave
 * notes for it. So there is no second hand in the game, and hardly anything to lock.
 */

#ifndef CLOUD_LINK_H
#define CLOUD_LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cloud_plan.h"
#include "cloud_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* How far an app has got with this miner. The apps ask by Bluetooth or on the local network. */
typedef enum {
    CLOUD_APP_OUT = 0, // in no app; an app on the local network can find the miner and ask for it
    CLOUD_APP_READY,   // an app has asked for it, and the cloud is ready
    CLOUD_APP_IN,      // in somebody's app
} cloud_app_t;

/*
 * What this module needs from the miner around it. The firmware fills this in (cloud_miner.c). All
 * functions are called from the task of the cloud, only has_network() from anywhere. The texts that
 * they return are freed with free().
 */
typedef struct {
    const char *host;                                // the address of the cloud
    uint16_t port;
    bool (*has_network)(void);
    bool (*get_id)(char *id, size_t size);           // the identifier, 64 characters
    bool (*get_app_key)(char *key, size_t size);     // what the app signs with; false when there is none
    void (*get_limits)(cloud_limits_t *limits);
    char *(*get_info)(void);                         // the answer to /api/v1/info
    char *(*get_report)(void);                       // the status report
    char *(*handle)(const char *path, const char *param); // does what a command says
    void (*set_app)(cloud_app_t app);
    void (*lock_app_out)(void);                      // the same, with a new key, and open for new phones over Bluetooth
} cloud_miner_t;

/* What the web page and the screen show. */
typedef struct {
    bool started;
    bool network;    // the miner is on the Wi-Fi at home
    bool on;         // the owner wants the cloud
    bool online;     // and it works
    bool app_waits;  // the app wants to add this miner, but it is not verified, or the cloud is off
    bool pools;      // the app may change the pools through the cloud
    bool pools_asked; // it has tried to, and may not
    bool unsaved;    // the flash memory has not taken the last change yet
    cloud_mode_t mode;
    cloud_reason_t reason; // what is going on now
    cloud_reason_t result; // how it ended the last time
    char developer[CLOUD_DEVELOPER_SIZE];
    char link[128]; // these three only while the owner should enter a code
    char code[16];
    uint32_t seconds;
    uint32_t retry;     // seconds until the next try; 0: right now, or never
    uint32_t failures;  // tries since the last success
    uint64_t last_word; // when the cloud said something the last time, in milliseconds since the start
} cloud_view_t;

/* Starts the task. The cloud stays off unless the owner has switched it on before. */
bool cloud_link_start(const cloud_miner_t *miner);

void cloud_link_view(cloud_view_t *view);

/* What the owner has ticked on the page before pressing "Verify with GitHub". */
typedef struct {
    bool news;      // "also send me news"
    uint16_t terms; // the version of the terms of use that the owner has accepted, 0 for none; see TERMS.md
} cloud_ticks_t;

/* Presses a button. The result shows up in the view a moment later. False when the task is not
 * there, or so busy that it cannot even take a note. Only CLOUD_PRESS_VERIFY looks at the ticks. */
bool cloud_link_press(cloud_press_t press, cloud_ticks_t ticks);

/* Sends a report soon. True when somebody is there to hear it. */
bool cloud_link_report_now(void);

/* Sends more reports than usual for a while, because something is happening. */
void cloud_link_report_often(void);

/* For the factory reset: the cloud is off, the developer is forgotten, and nothing starts again
 * before the next restart. */
void cloud_link_factory_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* CLOUD_LINK_H */
