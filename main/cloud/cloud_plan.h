/*
 * cloud_plan.h - when the miner connects to the StarMiner Cloud, and what it says first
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
 * The connection is the simple part. The hard part is everything around it: the owner presses a
 * button while the Wi-Fi is down, the cloud says "not now", the power goes off in the middle.
 * So all of these decisions live here, away from the network code, and a computer can play
 * through them in no time (test-kit/host/test_cloud_plan.c).
 *
 *            verify                        welcome
 *    OFF  ------------->  VERIFYING  ------------------>  WORKING
 *     ^                       |                            |  |
 *     |     declined, expired, taken ...                   |  |  give up this miner
 *     +<----------------------+                            |  v
 *     +<-------------  disconnect  ------------------------+  RELEASING
 *     +<-------------------  released  -------------------------+
 *
 * Off is where every miner starts, and where it stays if nobody presses the button. Mining, the
 * web page and the local network do not care about any of this.
 *
 * Every verification makes new keys, one for the cloud and one for the app, and the old ones open
 * nothing from that moment on. So the button "Make a new key" on the web page is simply the same
 * button again: the miner goes from WORKING to VERIFYING, and if the answer is no, it goes back
 * and keeps the keys it had. After a yes, the miner has to be added in the app again.
 *
 * How to use it: tell the plan what has happened (cloud_plan_opened, _heard, _lost ...). Each of
 * these functions returns what has to be done now, as a set of CLOUD_TODO_ flags. In between, ask
 * cloud_plan_tick() what is due.
 */

#ifndef CLOUD_PLAN_H
#define CLOUD_PLAN_H

#include <stdbool.h>
#include <stdint.h>

#include "cloud_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    CLOUD_OFF = 0,
    CLOUD_WORKING,   // connected, or trying to be: sends reports, takes commands
    CLOUD_VERIFYING, // the owner is showing the miner to GitHub
    CLOUD_RELEASING, // the owner gives the miner away
} cloud_mode_t;

/* What people can do, on the web page or with the app. */
typedef enum {
    CLOUD_PRESS_VERIFY = 0, // for the first time, or again to get a new key
    CLOUD_PRESS_CANCEL,
    CLOUD_PRESS_CONNECT,
    CLOUD_PRESS_DISCONNECT,
    CLOUD_PRESS_RELEASE,
    CLOUD_PRESS_ALLOW_POOLS, // the app may change the pools through the cloud
    CLOUD_PRESS_LOCK_POOLS,  // it may not, and that is how every miner starts
    CLOUD_PRESS_PAIR,        // somebody is adding the miner in the app
} cloud_press_t;

/* What the caller has to do. More than one can be set, and the order here is the order to do them.
 * First everything that is stored: closing a connection takes as long as the other side likes, and
 * "disconnect" has to be true after the next power cut, too. */
enum {
    CLOUD_TODO_KEEP_KEY = 1 << 0, // the key of this verification is good: it takes the place of the old one
    CLOUD_TODO_FORGET = 1 << 1,   // delete the key
    CLOUD_TODO_SAVE = 1 << 2,     // store what cloud_plan_stored() says, and `developer`
    CLOUD_TODO_CLOSE = 1 << 3,    // say goodbye properly and close the connection
    CLOUD_TODO_LOCK_OUT = 1 << 4, // make a new key for the app, too: the old one opens nothing any more
    CLOUD_TODO_NOT_YET = 1 << 5,  // the miner is in no app, and an app may ask for it
    CLOUD_TODO_READY = 1 << 6,    // the cloud is ready, the app can add the miner now
    CLOUD_TODO_ADDED = 1 << 7,    // the miner is in somebody's app
    CLOUD_TODO_CONNECT = 1 << 8,  // open a connection; the first message depends on the mode
};

typedef struct {
    // These three survive a restart. The key does too, but it is not kept here.
    bool on;                              // the owner wants the cloud
    bool pools;                           // and lets the app change the pools through it
    char developer[CLOUD_DEVELOPER_SIZE]; // who has verified the miner; empty: nobody

    cloud_mode_t mode;
    bool open;           // there is a connection, or one is being made
    bool inside;         // the cloud has let us in
    bool heard;          // and it has said something
    cloud_state_t state; // the last thing that it said
    uint64_t state_at;

    cloud_reason_t result; // how it ended the last time, for the web page
    bool pools_asked;       // the app has tried to change the pools, and may not; for the web page, too
    bool app_waits;         // the app wants to add the miner, but it is not verified yet, or the cloud is off
    uint64_t app_since;     // when an app has begun to add the miner the last time; 0: not since the start
    uint64_t pairing_until; // it is doing so right now, and gives up at this time; 0: it is not
    bool app_called;        // it has heard that the cloud is ready, and does the rest without us

    uint64_t since;      // when the last of these three changed
    uint64_t good_since; // online without a break since then
    uint64_t next_try;
    uint64_t give_up_at; // only while verifying or releasing
    uint32_t pause;      // how long the last wait was
    uint32_t (*dice)(void);
} cloud_plan_t;

/*
 * All times are milliseconds since the start of the miner.
 *
 * `dice` returns a random number. A thousand miners that come back after the same power cut must
 * not all knock on the same door in the same second.
 */
void cloud_plan_start(cloud_plan_t *plan, bool on, bool pools, const char *developer, uint32_t (*dice)(void), uint64_t now);

/* False when the button makes no sense right now. `todo` is set in any case. */
bool cloud_plan_press(cloud_plan_t *plan, cloud_press_t press, uint64_t now, unsigned *todo);

/*
 * What the miner shall find at its next start. That is `on` and `pools`, with one exception: whoever
 * gives up a miner may pull the plug in the next second. So from that moment on it is stored as switched
 * off, long before the cloud has answered, and only "Cancel" brings it back.
 */
void cloud_plan_stored(const cloud_plan_t *plan, bool *on, bool *pools);

unsigned cloud_plan_opened(cloud_plan_t *plan, uint64_t now);                                // the cloud let us in
unsigned cloud_plan_refused(cloud_plan_t *plan, int code, uint64_t now);                     // it did not; the code of MQTT
unsigned cloud_plan_lost(cloud_plan_t *plan, uint64_t now);                                  // no connection, or no more
unsigned cloud_plan_heard(cloud_plan_t *plan, const cloud_state_t *state, uint64_t now);     // a message under "state"
unsigned cloud_plan_in_app(cloud_plan_t *plan, bool added, uint64_t now);                    // somebody has added or removed the miner
unsigned cloud_plan_no_key(cloud_plan_t *plan, uint64_t now);                                // there is nothing to show at the door

/*
 * What is due now? In `wait` it returns after how many milliseconds to ask again. `network` tells
 * whether the miner has an address on the local network at all.
 */
unsigned cloud_plan_tick(cloud_plan_t *plan, bool network, uint64_t now, uint32_t *wait);

/* How many seconds the code on the web page can still be used. */
uint32_t cloud_plan_code_seconds(const cloud_plan_t *plan, uint64_t now);

#ifdef __cplusplus
}
#endif

#endif /* CLOUD_PLAN_H */
