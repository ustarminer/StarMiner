/*
 * cloud_protocol.h - what a miner and the StarMiner Cloud say to each other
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
 * The short version
 * -----------------
 * The miner opens one connection: MQTT inside TLS. It proves who it is with a key that it made
 * itself, says hello, sends a status report every 15 seconds and waits for commands. Everything
 * travels as small JSON texts under five topics:
 *
 *     starminer/v1/<id of the miner>/hello      miner -> cloud   "this is my firmware, my model ..."
 *     starminer/v1/<id of the miner>/status     miner -> cloud   the report
 *     starminer/v1/<id of the miner>/result     miner -> cloud   how a command went
 *     starminer/v1/<id of the miner>/command    cloud -> miner
 *     starminer/v1/<id of the miner>/state      cloud -> miner   "you are online", "enter this code"
 *
 * Two more first messages can take the place of hello: "verify" (the owner wants to verify the
 * miner with a GitHub account) and "release" (the owner gives the miner away).
 *
 * This file only works with texts and numbers. It knows nothing about networks, tasks or flash
 * memory, and that is on purpose: everything that decides whether the miner does what it is told
 * sits here, in one place, where a normal computer can test it.
 *
 * Whom does the miner trust?
 * --------------------------
 * Not the cloud, at least not more than it has to. The server can say "power off", but the miner
 * only listens when the command is signed by the app of the owner. The key for that signature is
 * shared between the app and the miner; no server has it. On top of that there is a short list of
 * commands that exist at all. Two things are not on it, whoever asks: new firmware, and another
 * Wi-Fi network. Both are done at home, on the web page of the miner or over Bluetooth.
 */

#ifndef CLOUD_PROTOCOL_H
#define CLOUD_PROTOCOL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CLOUD_PROTOCOL_VERSION 1

#define CLOUD_SECRET_LEN 32    // bytes; stays inside the miner
#define CLOUD_KEY_SIZE 44      // text made from it, with the closing zero
#define CLOUD_TOPIC_SIZE 96
#define CLOUD_MESSAGE_MAX 4096 // a longer message from the cloud is not read
#define CLOUD_DEVELOPER_SIZE 40 // a GitHub name has at most 39 characters

/* ---- the key ------------------------------------------------------------------------------- */

/* True for a plain host name such as "cloud.example.com". */
bool cloud_host_is_valid(const char *host);

/*
 * Makes the key that the miner shows to one host. The secret never leaves the miner, and another
 * host gets another key: whoever runs another cloud learns nothing that opens ours.
 */
bool cloud_make_key(const uint8_t secret[CLOUD_SECRET_LEN], const char *host, char key[CLOUD_KEY_SIZE]);

/* ---- topics -------------------------------------------------------------------------------- */

typedef enum {
    CLOUD_TOPIC_NONE = 0,
    CLOUD_TOPIC_COMMAND,
    CLOUD_TOPIC_STATE,
} cloud_topic_t;

/* Writes the topic for "hello", "status" ... of this miner. */
bool cloud_make_topic(const char *id, const char *name, char topic[CLOUD_TOPIC_SIZE]);

/* Tells which of our two topics a message came under. The text needs no closing zero. */
cloud_topic_t cloud_match_topic(const char *id, const char *topic, size_t length);

/* ---- what the cloud tells us about itself ---------------------------------------------------- */

typedef enum {
    CLOUD_REASON_NONE = 0,
    CLOUD_REASON_CONNECTING,  // the cloud is still getting things ready
    CLOUD_REASON_UNREACHABLE, // the cloud has trouble on its own side, and keeps trying
    CLOUD_REASON_CONFIRM,     // somebody has to enter the code at GitHub

    // From here on it is a last word: the miner says goodbye and closes the connection.
    CLOUD_REASON_WELCOME,   // verified
    CLOUD_REASON_VERIFY,    // the cloud does not know our key, the owner has to verify the miner
    CLOUD_REASON_DECLINED,  // "no" at GitHub
    CLOUD_REASON_EXPIRED,   // nobody entered the code in time
    CLOUD_REASON_NO_EMAIL,  // the GitHub account has no verified e-mail address
    CLOUD_REASON_TAKEN,     // another developer has registered this miner
    CLOUD_REASON_LIMIT,     // the developer has as many miners as one account can have
    CLOUD_REASON_BLOCKED,   // support has blocked the miner or the account
    CLOUD_REASON_TRY_LATER, // too many questions in a short time
    CLOUD_REASON_RELEASED,  // the miner was given up, as we asked
    CLOUD_REASON_ELSEWHERE, // the same key is in use in another place
    CLOUD_REASON_REFUSED,   // the miner itself says this, when the cloud does not even open the door
    CLOUD_REASON_OTHER,     // a word that this firmware does not know yet
} cloud_reason_t;

/* The word that travels, such as "no-email". */
const char *cloud_reason_name(cloud_reason_t reason);
bool cloud_reason_is_last_word(cloud_reason_t reason);

typedef struct {
    bool online;     // the app can see the miner
    bool registered; // the app can add the miner
    cloud_reason_t reason;
    char link[128];   // where the code is entered; empty unless it is an address that we know
    char code[16];
    uint32_t seconds; // how long the code can still be used
    char developer[CLOUD_DEVELOPER_SIZE];
} cloud_state_t;

bool cloud_parse_state(const char *text, size_t length, cloud_state_t *state);

/* ---- commands ------------------------------------------------------------------------------ */

typedef enum {
    CLOUD_KIND_UNKNOWN = 0, // not on the list
    CLOUD_KIND_HEART,       // "are you there?", needs no answer
    CLOUD_KIND_CLOCK,       // the app asks for our clock; these three come without a signature,
    CLOUD_KIND_ADDED,       // because the cloud itself sends them: somebody has added the miner in
    CLOUD_KIND_REMOVED,     // the app, or removed it
    CLOUD_KIND_ORDER,       // makes the miner do something, and needs the signature of the owner
} cloud_kind_t;

/*
 * Every signature contains a tick: what the clock of the miner said when the app signed. A tick is
 * the time since the miner started, in milliseconds, plus a large random number that is new for
 * every connection, and after an hour at the latest. So a signature from last week can never fit
 * again, and nobody can let the app sign today for a moment of tomorrow.
 *
 * Fifteen digits, because the number passes through programs that keep numbers as floating point
 * (the app does, and so does cJSON here). Up to that length nothing gets lost on the way.
 */
#define CLOUD_TICK_MAX 999999999999999ull

typedef struct {
    cloud_kind_t kind;
    char path[40];
    uint64_t tick;
    char token[65];   // the signature
    char param[1024]; // JSON, or empty. The command handlers of the firmware take no more.
    bool param_ok;
    bool allowed; // false: this one needs a word from the owner at home, and there is none
} cloud_command_t;

/*
 * What the board can take, and what the owner allows.
 *
 * The frequencies and voltages are the ones that this board is made for. The web page lets the owner
 * go beyond them, at home, at their own risk and with an eye on the thermometer. From far away nobody
 * can.
 */
typedef struct {
    uint16_t min_frequency, max_frequency; // MHz
    uint16_t min_voltage, max_voltage;     // mV
    bool pools;                            // the app may change the pools through the cloud
} cloud_limits_t;

/*
 * False when the text is not a command at all. Then there is nothing to answer either.
 *
 * What ends up in `param` is never the text that came in. It is written anew, from the values that
 * this file knows and has checked. A trick that hides in the original stays behind.
 */
bool cloud_parse_command(const char *text, size_t length, const cloud_limits_t *limits, cloud_command_t *command);

#define CLOUD_WINDOW_MS (5u * 60u * 1000u) // how long a signature can be used
#define CLOUD_PER_MINUTE 30u               // commands and questions, each

/*
 * The memory of the doorkeeper: which signatures have been used already. A signature works once,
 * and only for five minutes, so nobody can record a "power off" today and play it again tomorrow.
 * The list has room for all that can come in during that time.
 */
typedef struct {
    struct {
        uint64_t tick; // 0: this place is free
        uint8_t token[16];
    } seen[CLOUD_PER_MINUTE * (CLOUD_WINDOW_MS / 60000u + 1u)];
    uint64_t minute;            // when the current minute began
    uint32_t orders, questions; // how many since then
} cloud_guard_t;

#define CLOUD_IGNORE 1 // more than the cloud ever sends: no answer

/*
 * Decides about a command. 0 means go ahead, CLOUD_IGNORE means say nothing, anything else is the
 * error code (errcode.h) for the answer.
 *
 *   id       identifier of this miner
 *   app_key  the key that this miner shares with the app of its owner
 *   now      the clock of the miner, see cloud_link.c
 */
int cloud_check_command(cloud_guard_t *guard, const cloud_command_t *command, const char *id, const char *app_key,
                        uint64_t now);

/* ---- what we send -------------------------------------------------------------------------- */

/*
 * Each of these returns a text that the caller frees, or NULL when there is no memory. Whatever
 * looks like a password is masked here, however it got into the text.
 */

/* `info` is the answer of the firmware to "/api/v1/info". */
char *cloud_make_hello(const char *info, bool pairing, const char *bluetooth_address);

/*
 * The first message when the owner wants to verify the miner. The key that logs in is a new one.
 * `terms` is the version of the terms of use that the owner has accepted.
 * `previous_key` is the one that was good until now, or NULL: it shows the cloud that it is still
 * the same miner. Somebody who has bought it from its former owner needs this.
 */
char *cloud_make_verify(const char *info, bool news, unsigned terms, const char *previous_key);

/* `heart` is the report that the firmware also gives on the local network. */
char *cloud_make_status(const char *heart, uint64_t now);

/* `handled` is what the command handler returned, or NULL when the command was refused. */
char *cloud_make_result(const cloud_command_t *command, int code, const char *handled, uint64_t now);

#ifdef __cplusplus
}
#endif

#endif /* CLOUD_PROTOCOL_H */
