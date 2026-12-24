/*
 * cloud_protocol.c - what a miner and the StarMiner Cloud say to each other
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
 * Start with cloud_protocol.h, it explains the idea. This file has the details, in the same order.
 */

#include "cloud_protocol.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "errcode.h"
#include "mbedtls/base64.h"
#include "mbedtls/md.h"
#include "mbedtls/platform_util.h"

#define PREFIX "starminer/v1/"
#define ID_LENGTH 64
#define MASK "*****" // the app shows this for a password, and sends it back when nobody changed it

/* ---- small helpers ------------------------------------------------------------------------- */

static bool hmac_sha256(const uint8_t *key, size_t key_length, const char *text, uint8_t mac[32])
{
    const mbedtls_md_info_t *sha256 = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    return sha256 && mbedtls_md_hmac(sha256, key, key_length, (const unsigned char *)text, strlen(text), mac) == 0;
}

/* Only letters, digits and the characters in `extra`, and not empty. */
static bool consists_of(const char *text, const char *extra)
{
    if (!text || !*text) return false;
    for (; *text; text++) {
        if (!isalnum((unsigned char)*text) && !strchr(extra, *text)) return false;
    }
    return true;
}

/* True when the text fits and has nothing in it but ordinary visible characters. */
static bool is_plain(const char *text, size_t max, const char *forbidden)
{
    if (!text || strlen(text) > max) return false;
    for (; *text; text++) {
        if (*text < ' ' || *text > '~' || strchr(forbidden, *text)) return false;
    }
    return true;
}

static const cJSON *get(const cJSON *object, const char *name)
{
    return cJSON_GetObjectItemCaseSensitive(object, name);
}

static const char *get_text(const cJSON *object, const char *name)
{
    const cJSON *item = get(object, name);
    return cJSON_IsString(item) ? item->valuestring : NULL;
}

/* A whole number between two others. cJSON itself is happy with 1.5 and with 1e300. */
static bool get_whole(const cJSON *item, double min, double max, double *value)
{
    if (!cJSON_IsNumber(item) || !(item->valuedouble >= min && item->valuedouble <= max)) return false;
    *value = item->valuedouble;
    return floor(*value) == *value;
}

/*
 * Our messages are flat: none of them needs more than four levels of brackets. A text with more than
 * eight is not one of ours, so it is turned away here, before cJSON gets to see it.
 */
#define MAX_DEPTH 8

static bool is_flat_enough(const char *text, size_t length)
{
    bool quoted = false;
    int depth = 0;
    for (size_t i = 0; i < length; i++) {
        const char c = text[i];
        if (quoted) {
            if (c == '\\') i++;
            else if (c == '"') quoted = false;
        } else if (c == '"') {
            quoted = true;
        } else if (c == '[' || c == '{') {
            if (++depth > MAX_DEPTH) return false;
        } else if (c == ']' || c == '}') {
            if (--depth < 0) return false;
        }
    }
    return true;
}

/* Reads a text that came from outside: exactly one JSON value, and nothing after it. */
static cJSON *read_json(const char *text, size_t length)
{
    if (!text || !length || length > CLOUD_MESSAGE_MAX || memchr(text, '\0', length) || !is_flat_enough(text, length)) {
        return NULL;
    }
    const char *end = NULL;
    cJSON *json = cJSON_ParseWithLengthOpts(text, length, &end, false);
    if (!json) return NULL;
    while (end && end < text + length && strchr(" \t\r\n", *end)) end++;
    if (end != text + length) {
        cJSON_Delete(json);
        return NULL;
    }
    return json;
}

/* ---- the key ------------------------------------------------------------------------------- */

bool cloud_host_is_valid(const char *host)
{
    if (!consists_of(host, ".-") || strlen(host) > 100 || !strchr(host, '.')) return false;
    // No empty part ("a..b") and no part that starts or ends with a hyphen.
    for (const char *c = host; *c; c++) {
        const bool edge = c == host || c[-1] == '.' || c[1] == '.' || c[1] == '\0';
        if (edge && !isalnum((unsigned char)*c)) return *c == '.' && c != host && c[-1] != '.' && c[1] != '.' && c[1];
    }
    return true;
}

bool cloud_make_key(const uint8_t secret[CLOUD_SECRET_LEN], const char *host, char key[CLOUD_KEY_SIZE])
{
    key[0] = '\0';
    if (!cloud_host_is_valid(host)) return false;

    char text[128];
    snprintf(text, sizeof(text), "starminer-cloud-key-v1\n%s", host);
    for (char *c = text; *c; c++) *c = (char)tolower((unsigned char)*c);

    uint8_t mac[32];
    unsigned char base64[48];
    size_t length = 0;
    const bool ok = hmac_sha256(secret, CLOUD_SECRET_LEN, text, mac) &&
                    mbedtls_base64_encode(base64, sizeof(base64), &length, mac, sizeof(mac)) == 0 &&
                    length == CLOUD_KEY_SIZE;
    if (ok) {
        // The kind of base64 that is safe in an address: "-" and "_", and no "=" at the end.
        for (size_t i = 0; i < CLOUD_KEY_SIZE - 1; i++) {
            key[i] = base64[i] == '+' ? '-' : base64[i] == '/' ? '_' : (char)base64[i];
        }
        key[CLOUD_KEY_SIZE - 1] = '\0';
    }
    mbedtls_platform_zeroize(mac, sizeof(mac));
    mbedtls_platform_zeroize(base64, sizeof(base64));
    return ok;
}

/* ---- topics -------------------------------------------------------------------------------- */

bool cloud_make_topic(const char *id, const char *name, char topic[CLOUD_TOPIC_SIZE])
{
    topic[0] = '\0';
    if (!consists_of(id, "") || strlen(id) != ID_LENGTH || !consists_of(name, "") || strlen(name) > 16) return false;
    snprintf(topic, CLOUD_TOPIC_SIZE, PREFIX "%s/%s", id, name);
    return true;
}

cloud_topic_t cloud_match_topic(const char *id, const char *topic, size_t length)
{
    static const struct {
        const char *name;
        cloud_topic_t topic;
    } names[] = {{"command", CLOUD_TOPIC_COMMAND}, {"state", CLOUD_TOPIC_STATE}};

    char ours[CLOUD_TOPIC_SIZE];
    for (size_t i = 0; topic && i < sizeof(names) / sizeof(names[0]); i++) {
        if (cloud_make_topic(id, names[i].name, ours) && strlen(ours) == length && memcmp(ours, topic, length) == 0) {
            return names[i].topic;
        }
    }
    return CLOUD_TOPIC_NONE;
}

/* ---- what the cloud tells us about itself ---------------------------------------------------- */

static const char *const reasons[] = {
    [CLOUD_REASON_NONE] = "",
    [CLOUD_REASON_CONNECTING] = "connecting",
    [CLOUD_REASON_UNREACHABLE] = "service-not-reachable",
    [CLOUD_REASON_CONFIRM] = "confirm",
    [CLOUD_REASON_WELCOME] = "welcome",
    [CLOUD_REASON_VERIFY] = "verify",
    [CLOUD_REASON_DECLINED] = "declined",
    [CLOUD_REASON_EXPIRED] = "expired",
    [CLOUD_REASON_NO_EMAIL] = "no-email",
    [CLOUD_REASON_TAKEN] = "taken",
    [CLOUD_REASON_LIMIT] = "limit",
    [CLOUD_REASON_BLOCKED] = "blocked",
    [CLOUD_REASON_TRY_LATER] = "try-later",
    [CLOUD_REASON_RELEASED] = "released",
    [CLOUD_REASON_ELSEWHERE] = "elsewhere",
    [CLOUD_REASON_REFUSED] = "refused",
    [CLOUD_REASON_OTHER] = "other",
};

const char *cloud_reason_name(cloud_reason_t reason)
{
    return (unsigned)reason < sizeof(reasons) / sizeof(reasons[0]) ? reasons[reason] : reasons[CLOUD_REASON_OTHER];
}

bool cloud_reason_is_last_word(cloud_reason_t reason)
{
    return reason >= CLOUD_REASON_WELCOME;
}

static cloud_reason_t reason_from(const char *name)
{
    if (!name) return CLOUD_REASON_NONE;
    for (size_t i = 0; i < CLOUD_REASON_OTHER; i++) {
        if (strcmp(name, reasons[i]) == 0) return (cloud_reason_t)i;
    }
    return CLOUD_REASON_OTHER;
}

/* Copies a word, or nothing at all when there is something in it that does not belong there. */
static void copy_word(const cJSON *json, const char *name, const char *extra, char *out, size_t size)
{
    const char *text = get_text(json, name);
    const bool ok = consists_of(text, extra) && strlen(text) < size;
    snprintf(out, size, "%s", ok ? text : "");
}

/*
 * The web page of the miner shows this link as a button, right next to a code. That is what a
 * phishing page looks like, too. So the cloud can name a page, but only one that we know. At GitHub
 * that is a single page, the one for these codes: everybody can put a page of their own there.
 */
static bool link_is_ours(const char *link)
{
    static const char *const places[] = {"https://ustarminer.github.io/", "https://ustarminer.com/",
                                         "https://www.ustarminer.com/"};
    if (strcmp(link, "https://github.com/login/device") == 0) return true;
    for (size_t i = 0; i < sizeof(places) / sizeof(places[0]); i++) {
        if (strncmp(link, places[i], strlen(places[i])) == 0) return true;
    }
    return false;
}

bool cloud_parse_state(const char *text, size_t length, cloud_state_t *state)
{
    memset(state, 0, sizeof(*state));
    cJSON *json = read_json(text, length);
    const bool ok = cJSON_IsObject(json);
    if (ok) {
        state->online = cJSON_IsTrue(get(json, "online"));
        state->registered = cJSON_IsTrue(get(json, "registered"));
        state->reason = reason_from(get_text(json, "reason"));
        copy_word(json, "link", ":/.-_?=&", state->link, sizeof(state->link));
        if (!link_is_ours(state->link)) state->link[0] = '\0';
        copy_word(json, "code", "-", state->code, sizeof(state->code));
        copy_word(json, "developer", "-", state->developer, sizeof(state->developer));
        double seconds;
        if (get_whole(get(json, "seconds"), 0, 3600, &seconds)) state->seconds = (uint32_t)seconds;
    }
    cJSON_Delete(json);
    return ok;
}

/* ---- commands: the parameters ---------------------------------------------------------------- */

/*
 * One function for every kind of parameters. It gets what came in and returns a new JSON value
 * with what may pass, or NULL when something is wrong with it.
 *
 * Why not simply hand on what came in? Because two programs never read the same text in quite the
 * same way. The command handlers, for example, take "Frequency" for "frequency", and of two values
 * with the same name they take the first one. A check that does not know about this can be
 * tricked. With a fresh text there is nothing left to be tricked with.
 */
typedef cJSON *rule_t(const cJSON *param, const cloud_limits_t *limits);

static cJSON *finish(cJSON *clean, bool ok)
{
    if (ok) return clean;
    cJSON_Delete(clean);
    return NULL;
}

/* {"power_mode": "low"} */
static cJSON *rule_power_mode(const cJSON *param, const cloud_limits_t *limits)
{
    (void)limits;
    const char *mode = get_text(param, "power_mode");
    if (!mode || (strcmp(mode, "low") && strcmp(mode, "normal") && strcmp(mode, "high"))) return NULL;
    cJSON *clean = cJSON_CreateObject();
    return finish(clean, cJSON_AddStringToObject(clean, "power_mode", mode));
}

/* {"scheduleds": [{"on_hour": 8, "on_min": 0, "on_sec": 0, "off_hour": 23, ...}, ...]} */
static const struct {
    const char *name;
    int max;
} clock_fields[] = {{"on_hour", 23}, {"on_min", 59}, {"on_sec", 59}, {"off_hour", 23}, {"off_min", 59}, {"off_sec", 59}};

static bool copy_schedule(const cJSON *from, cJSON *to)
{
    for (size_t i = 0; i < sizeof(clock_fields) / sizeof(clock_fields[0]); i++) {
        double value;
        if (!get_whole(get(from, clock_fields[i].name), 0, clock_fields[i].max, &value) ||
            !cJSON_AddNumberToObject(to, clock_fields[i].name, value)) {
            return false;
        }
    }
    return true;
}

static cJSON *rule_scheduled(const cJSON *param, const cloud_limits_t *limits)
{
    (void)limits;
    const cJSON *list = get(param, "scheduleds"), *item;
    const int count = cJSON_IsArray(list) ? cJSON_GetArraySize(list) : 0;
    if (count < 1 || count > 6) return NULL; // the miner has room for six

    cJSON *clean = cJSON_CreateObject();
    cJSON *out = cJSON_AddArrayToObject(clean, "scheduleds");
    bool ok = out;
    cJSON_ArrayForEach(item, list) {
        cJSON *slot = cJSON_CreateObject();
        ok = ok && cJSON_AddItemToArray(out, slot);
        if (!ok) {
            cJSON_Delete(slot);
            break;
        }
        ok = copy_schedule(item, slot);
    }
    return finish(clean, ok);
}

/*
 * {"pools": [{"url": "pool.example.org", "port": 3333, "user": "bc1q...", "passwd": "*****"}, ...]}
 *
 * The miner uses two pools, the second one when the first is down. The app may send a third, empty
 * one, and nobody looks at it. A field that is missing keeps its old value, and so does a password
 * that comes back as "*****".
 *
 * User and password end up inside a JSON text for the pool, and that text is put together by hand
 * (stratum_api.c). Hence no quotes and no backslashes.
 */
static bool copy_pool(const cJSON *from, cJSON *to)
{
    static const struct {
        const char *name, *forbidden;
        size_t max;
    } texts[] = {{"url", " \"\\<>", 127}, {"user", "\"\\<>", 191}, {"passwd", "\"\\<>", 127}, {"coin_type", " \"\\<>", 15}};

    if (!cJSON_IsObject(from)) return false;
    for (size_t i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) {
        if (!get(from, texts[i].name)) continue;
        const char *text = get_text(from, texts[i].name);
        if (!is_plain(text, texts[i].max, texts[i].forbidden) || !cJSON_AddStringToObject(to, texts[i].name, text)) {
            return false;
        }
    }
    double value;
    if (get(from, "port") &&
        (!get_whole(get(from, "port"), 0, 65535, &value) || !cJSON_AddNumberToObject(to, "port", value))) {
        return false;
    }
    if (get(from, "tls") && (!get_whole(get(from, "tls"), 0, 2, &value) || !cJSON_AddNumberToObject(to, "tls", value))) {
        return false;
    }
    if (get(from, "cert")) { // a certificate has line breaks, everything else in it is plain
        const char *cert = get_text(from, "cert");
        for (const char *c = cert; c && *c; c++) {
            if ((*c < ' ' && *c != '\n' && *c != '\r') || *c > '~') return false;
        }
        if (!cert || !cJSON_AddStringToObject(to, "cert", cert)) return false;
    }
    return true;
}

static cJSON *rule_pools(const cJSON *param, const cloud_limits_t *limits)
{
    (void)limits;
    const cJSON *list = get(param, "pools");
    const int count = cJSON_IsArray(list) ? cJSON_GetArraySize(list) : 0;
    if (count < 2 || count > 4) return NULL;

    cJSON *clean = cJSON_CreateObject();
    cJSON *out = cJSON_AddArrayToObject(clean, "pools");
    bool ok = out;
    for (int i = 0; ok && i < 2; i++) {
        cJSON *pool = cJSON_CreateObject();
        ok = cJSON_AddItemToArray(out, pool);
        if (!ok) cJSON_Delete(pool);
        ok = ok && copy_pool(cJSON_GetArrayItem(list, i), pool);
    }
    return finish(clean, ok);
}

/*
 * Settings. The firmware has more than a hundred, and most of them are nobody's business from far
 * away: the pools are in there, and the name of the Wi-Fi network. The app uses three.
 */
static const char *const settings[] = {"frequency", "coreVoltage", "voltageTuningEnabled"};
enum { SETTINGS = sizeof(settings) / sizeof(settings[0]) };

/* ["frequency", "coreVoltage"] */
static cJSON *rule_config_get(const cJSON *param, const cloud_limits_t *limits)
{
    (void)limits;
    if (!cJSON_IsArray(param) || cJSON_GetArraySize(param) < 1) return NULL;
    bool wanted[SETTINGS] = {false};
    const cJSON *item;
    cJSON_ArrayForEach(item, param) {
        int which = 0;
        while (which < SETTINGS && !(cJSON_IsString(item) && strcmp(item->valuestring, settings[which]) == 0)) which++;
        if (which == SETTINGS || wanted[which]) return NULL;
        wanted[which] = true;
    }
    cJSON *clean = cJSON_CreateArray();
    bool ok = clean;
    for (int i = 0; ok && i < SETTINGS; i++) {
        if (!wanted[i]) continue;
        cJSON *name = cJSON_CreateString(settings[i]);
        ok = cJSON_AddItemToArray(clean, name);
        if (!ok) cJSON_Delete(name);
    }
    return finish(clean, ok);
}

/*
 * {"frequency": 525, "coreVoltage": 1150, "voltageTuningEnabled": true}
 *
 * This is the one command that could do harm to the hardware. The firmware itself takes any number
 * up to 65535 here, which is fine for somebody who sits next to the miner. From outside only the
 * range of this board is possible, the same range that the web page offers in its two lists.
 */
static cJSON *rule_config_set(const cJSON *param, const cloud_limits_t *limits)
{
    if (!cJSON_IsObject(param) || !limits || !limits->max_frequency || !limits->max_voltage) return NULL;
    cJSON *clean = cJSON_CreateObject();
    bool ok = clean && param->child;
    const cJSON *item;
    cJSON_ArrayForEach(item, param) {
        double value;
        if (!ok || get(clean, item->string)) { // the same name twice
            ok = false;
        } else if (strcmp(item->string, "frequency") == 0) {
            ok = cJSON_IsNumber(item) && item->valuedouble >= limits->min_frequency &&
                 item->valuedouble <= limits->max_frequency &&
                 cJSON_AddNumberToObject(clean, "frequency", item->valuedouble);
        } else if (strcmp(item->string, "coreVoltage") == 0) {
            ok = get_whole(item, limits->min_voltage, limits->max_voltage, &value) &&
                 cJSON_AddNumberToObject(clean, "coreVoltage", value);
        } else {
            ok = strcmp(item->string, "voltageTuningEnabled") == 0 && cJSON_IsBool(item) &&
                 cJSON_AddBoolToObject(clean, "voltageTuningEnabled", cJSON_IsTrue(item));
        }
        if (!ok) break;
    }
    return finish(clean, ok);
}

/* ---- commands: the list -------------------------------------------------------------------- */

/*
 * Everything that can be done from far away. If a command is not in this table, it does not exist
 * for the cloud, no matter what the rest of the firmware can do.
 *
 * Two things are missing on purpose. "upgrade": whoever can send new firmware owns the miner, and
 * then all the other rules are worth nothing. And the settings of the Wi-Fi: a password would have
 * to travel through a server. Both are easy to do at home, on the web page of the miner.
 *
 * And one thing needs a word from the owner first: "pools". The app signs the command, but not the
 * values in it (see signature_is_right). So a server on the way could put in a pool of its own, and
 * the work of the miner would go there. With the other commands that would be a nuisance, with this
 * one it is money. So the owner decides: it is off until somebody allows it on the page "Cloud".
 */
static const struct {
    const char *path;
    cloud_kind_t kind;
    rule_t *rule; // NULL: the command has no parameters, and whatever came along is dropped
} commands[] = {
    {"/api/v1/heart", CLOUD_KIND_HEART, NULL},
    {"/api/v1/tick_get", CLOUD_KIND_CLOCK, NULL},
    {"/mqtt/user/bind", CLOUD_KIND_ADDED, NULL},
    {"/mqtt/user/unbind", CLOUD_KIND_REMOVED, NULL},
    {"/api/v1/power_on", CLOUD_KIND_ORDER, NULL},
    {"/api/v1/power_off", CLOUD_KIND_ORDER, NULL},
    {"/api/v1/power_restart", CLOUD_KIND_ORDER, NULL},
    {"/api/v1/power_mode", CLOUD_KIND_ORDER, rule_power_mode},
    {"/api/v1/sleep", CLOUD_KIND_ORDER, NULL},
    {"/api/v1/reset", CLOUD_KIND_ORDER, NULL},
    {"/api/v1/scheduled", CLOUD_KIND_ORDER, rule_scheduled},
    {"/api/v1/scheduled_get", CLOUD_KIND_ORDER, NULL},
    {"/api/v1/led_start", CLOUD_KIND_ORDER, NULL},
    {"/api/v1/led_stop", CLOUD_KIND_ORDER, NULL},
    {"/api/v1/pools", CLOUD_KIND_ORDER, rule_pools},
    {"/api/v1/pools_get", CLOUD_KIND_ORDER, NULL},
    {"/api/v1/config_set", CLOUD_KIND_ORDER, rule_config_set},
    {"/api/v1/config_get", CLOUD_KIND_ORDER, rule_config_get},
    {"/api/v1/wifi_get", CLOUD_KIND_ORDER, NULL}, // the name of the network; the password stays here
};

bool cloud_parse_command(const char *text, size_t length, const cloud_limits_t *limits, cloud_command_t *command)
{
    memset(command, 0, sizeof(*command));
    cJSON *json = read_json(text, length);
    const char *path = get_text(json, "cmd");
    double tick = 0;
    const bool ok = consists_of(path, "/_") && strlen(path) < sizeof(command->path) &&
                    get_whole(get(json, "tick"), 1, (double)CLOUD_TICK_MAX, &tick);
    if (ok) {
        strcpy(command->path, path);
        command->tick = (uint64_t)tick;
        copy_word(json, "token", "", command->token, sizeof(command->token));
        for (size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++) {
            if (strcmp(path, commands[i].path) != 0) continue;
            command->kind = commands[i].kind;
            command->param_ok = !commands[i].rule;
            command->allowed = commands[i].rule != rule_pools || (limits && limits->pools);
            if (commands[i].rule) {
                cJSON *clean = commands[i].rule(get(json, "param"), limits);
                // cJSON wants a few bytes more than it uses in the end.
                command->param_ok = clean && cJSON_PrintPreallocated(clean, command->param, sizeof(command->param), false);
                if (!command->param_ok) command->param[0] = '\0';
                cJSON_Delete(clean);
            }
        }
    }
    cJSON_Delete(json);
    return ok;
}

/* ---- commands: yes or no --------------------------------------------------------------------- */

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/*
 * Is this the signature of the owner? It is an HMAC over three things, one right after the other:
 * the identifier of this miner, the command and the tick. The parameters are not part of it, because
 * the app of today does not sign them. Each of them has to pass a check of its own, and those are the
 * rules above. What could still cost the owner money works only if the owner has allowed it at home.
 */
static bool signature_is_right(const cloud_command_t *command, const char *id, const char *app_key,
                               uint8_t token[32])
{
    if (strlen(command->token) != 64) return false;
    for (int i = 0; i < 32; i++) {
        const int high = hex_digit(command->token[2 * i]), low = hex_digit(command->token[2 * i + 1]);
        if (high < 0 || low < 0) return false;
        token[i] = (uint8_t)(high << 4 | low);
    }

    // No key means no commands. Without this line an empty key would be a key like any other, and
    // everybody knows an empty key. It is empty for a moment after a factory reset.
    uint8_t key[64];
    size_t key_length = 0;
    if (!app_key || mbedtls_base64_decode(key, sizeof(key), &key_length, (const unsigned char *)app_key,
                                          strlen(app_key)) != 0 || key_length < 16) {
        return false;
    }

    char text[ID_LENGTH + sizeof(command->path) + 24];
    snprintf(text, sizeof(text), "%.64s%s%llu", id, command->path, (unsigned long long)command->tick);
    uint8_t right[32];
    unsigned difference = !hmac_sha256(key, key_length, text, right);
    for (int i = 0; i < 32; i++) difference |= token[i] ^ right[i]; // always all 32, so the time tells nothing
    mbedtls_platform_zeroize(key, sizeof(key));
    mbedtls_platform_zeroize(right, sizeof(right));
    return difference == 0;
}

static int judge(cloud_guard_t *guard, const cloud_command_t *command, const char *id, const char *app_key, uint64_t now)
{
    if (command->kind == CLOUD_KIND_UNKNOWN) return ERR_UNSUPPORTED;
    if (!command->param_ok) return ERR_INVALID_PARAM;
    if (command->kind != CLOUD_KIND_ORDER) return ERR_OK;

    uint8_t token[32];
    if (!signature_is_right(command, id, app_key, token)) return ERR_SECRET_KEY_INVALID;
    if (command->tick > now || now - command->tick > CLOUD_WINDOW_MS) return ERR_TIMEOUT;

    // Has it been here before? While we look through the list, we also find a free place in it.
    int place = -1;
    for (size_t i = 0; i < sizeof(guard->seen) / sizeof(guard->seen[0]); i++) {
        const bool old = !guard->seen[i].tick || now - guard->seen[i].tick > CLOUD_WINDOW_MS;
        if (old) {
            place = (int)i;
        } else if (memcmp(guard->seen[i].token, token, sizeof(guard->seen[i].token)) == 0) {
            return ERR_BUSY;
        }
    }
    if (place < 0 || guard->orders >= CLOUD_PER_MINUTE) return ERR_BUSY;
    guard->orders++;
    guard->seen[place].tick = command->tick;
    memcpy(guard->seen[place].token, token, sizeof(guard->seen[place].token));
    // This comes last, so that "not allowed" is always an answer to the owner: cloud_link.c tells them
    // on the web page where to allow it. Nobody else can make that line appear.
    return command->allowed ? ERR_OK : ERR_UNSUPPORTED;
}

int cloud_check_command(cloud_guard_t *guard, const cloud_command_t *command, const char *id, const char *app_key,
                        uint64_t now)
{
    if (!guard->minute || now - guard->minute >= 60000u) {
        guard->minute = now;
        guard->orders = guard->questions = 0;
    }
    if (command->kind == CLOUD_KIND_HEART) return ERR_OK;

    // Everything that is not an order of the owner costs one of the questions. When they are used
    // up, the miner stops answering, and first of all it stops calculating signatures.
    const bool order = command->kind == CLOUD_KIND_ORDER;
    if (guard->questions >= CLOUD_PER_MINUTE) return CLOUD_IGNORE;
    const int code = judge(guard, command, id, app_key, now);
    if (!order || code != ERR_OK) guard->questions++;
    return code;
}

/* ---- what we send -------------------------------------------------------------------------- */

/*
 * Written digit by digit, because cJSON prints large numbers as floating point, and sometimes with
 * an exponent. The cloud only reads whole numbers.
 */
static bool set_tick(cJSON *object, uint64_t tick)
{
    char digits[24];
    snprintf(digits, sizeof(digits), "%llu", (unsigned long long)tick);
    cJSON_DeleteItemFromObjectCaseSensitive(object, "tick");
    return cJSON_AddRawToObject(object, "tick", digits);
}

static bool sounds_secret(const char *name)
{
    static const char *const words[] = {"pass", "psk", "secret", "token", "private", "credential"};
    char lower[48];
    size_t n = 0;
    for (; name && name[n] && n < sizeof(lower) - 1; n++) lower[n] = (char)tolower((unsigned char)name[n]);
    lower[n] = '\0';
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        if (strstr(lower, words[i])) return true;
    }
    return false;
}

/*
 * The last pair of eyes. No text that leaves through this file should have a password in it, and
 * when the code was written none had. But the reports are put together somewhere else, by people
 * who may not think of the cloud when they add a field.
 */
static void hide_secrets(cJSON *object)
{
    for (cJSON *item = object ? object->child : NULL; item; item = item->next) {
        if (cJSON_IsObject(item) || cJSON_IsArray(item)) {
            hide_secrets(item);
        } else if (item->string && sounds_secret(item->string)) {
            if (cJSON_IsNumber(item)) {
                cJSON_SetNumberValue(item, 0);
            } else if (cJSON_IsString(item) && item->valuestring[0] && !cJSON_SetValuestring(item, MASK)) {
                item->valuestring[0] = '\0'; // no memory: better an empty text than the real one
            }
        }
    }
}

static char *print_and_delete(cJSON *json, bool ok)
{
    char *text = NULL;
    if (ok) {
        hide_secrets(json);
        text = cJSON_PrintUnformatted(json);
    }
    cJSON_Delete(json);
    return text;
}

/* Adds a short text about the miner. The cloud is strict here and takes nothing unusual. */
static bool add_fact(cJSON *object, const char *name, const char *text)
{
    char clean[65];
    size_t n = 0;
    for (; text && text[n] && n < sizeof(clean) - 1; n++) {
        const bool fine = isalnum((unsigned char)text[n]) || strchr(" ._:+/()-", text[n]);
        clean[n] = fine ? text[n] : '_';
    }
    clean[n] = '\0';
    return cJSON_AddStringToObject(object, name, clean);
}

static bool add_pools(cJSON *hello, const cJSON *pools)
{
    cJSON *out = cJSON_AddArrayToObject(hello, "pools");
    bool ok = out;
    const cJSON *item;
    cJSON_ArrayForEach(item, pools) {
        cJSON *pool = cJSON_CreateObject();
        ok = ok && cJSON_AddItemToArray(out, pool);
        if (!ok) {
            cJSON_Delete(pool);
            break;
        }
        const char *url = get_text(item, "url"), *user = get_text(item, "user");
        double port = 0, tls = 0;
        get_whole(get(item, "port"), 0, 65535, &port);
        get_whole(get(item, "tls"), 0, 255, &tls);
        ok = cJSON_AddStringToObject(pool, "url", url ? url : "") && cJSON_AddNumberToObject(pool, "port", port) &&
             cJSON_AddStringToObject(pool, "user", user ? user : "") && cJSON_AddNumberToObject(pool, "tls", tls);
        if (!ok || cJSON_GetArraySize(out) == 4) break;
    }
    return ok;
}

static bool add_schedules(cJSON *hello, const cJSON *schedules)
{
    cJSON *out = cJSON_AddArrayToObject(hello, "schedules");
    bool ok = out;
    const cJSON *item;
    cJSON_ArrayForEach(item, schedules) {
        cJSON *slot = cJSON_CreateObject();
        ok = ok && cJSON_AddItemToArray(out, slot);
        if (!ok) {
            cJSON_Delete(slot);
            break;
        }
        ok = copy_schedule(item, slot);
        if (!ok || cJSON_GetArraySize(out) == 6) break;
    }
    return ok;
}

char *cloud_make_hello(const char *info, bool pairing, const char *bluetooth_address)
{
    static const struct {
        const char *here, *there;
    } facts[] = {
        {"app_version", "firmware"}, {"sdk_version", "sdk"},     {"model", "model"},         {"hw_version", "hardware"},
        {"wireless_ip", "local_ip"}, {"timezone", "timezone"}, {"work_mode", "work_mode"}, {"power_mode", "power_mode"},
    };
    cJSON *in = info ? cJSON_Parse(info) : NULL;
    cJSON *hello = cJSON_CreateObject();
    bool ok = cJSON_IsObject(in) && cJSON_AddNumberToObject(hello, "protocol", CLOUD_PROTOCOL_VERSION) &&
              cJSON_AddBoolToObject(hello, "pairing", pairing) && add_fact(hello, "bluetooth", bluetooth_address);
    for (size_t i = 0; ok && i < sizeof(facts) / sizeof(facts[0]); i++) {
        ok = add_fact(hello, facts[i].there, get_text(in, facts[i].here));
    }
    ok = ok && add_pools(hello, get(in, "pools")) && add_schedules(hello, get(in, "scheduleds"));
    cJSON_Delete(in);
    return print_and_delete(hello, ok);
}

char *cloud_make_verify(const char *info, bool news, unsigned terms, const char *previous_key)
{
    cJSON *in = info ? cJSON_Parse(info) : NULL;
    cJSON *verify = cJSON_CreateObject();
    const bool ok = cJSON_IsObject(in) && cJSON_AddNumberToObject(verify, "protocol", CLOUD_PROTOCOL_VERSION) &&
                    add_fact(verify, "firmware", get_text(in, "app_version")) &&
                    cJSON_AddBoolToObject(verify, "news", news) && cJSON_AddNumberToObject(verify, "terms", terms) &&
                    (!previous_key || cJSON_AddStringToObject(verify, "previous", previous_key));
    cJSON_Delete(in);
    return print_and_delete(verify, ok);
}

char *cloud_make_status(const char *heart, uint64_t now)
{
    cJSON *status = heart ? cJSON_Parse(heart) : NULL;
    if (cJSON_IsObject(status)) {
        // The address on the internet: the miner sits behind a router and cannot know it.
        cJSON_DeleteItemFromObjectCaseSensitive(status, "wan_ip");
    }
    return print_and_delete(status, cJSON_IsObject(status) && set_tick(status, now));
}

char *cloud_make_result(const cloud_command_t *command, int code, const char *handled, uint64_t now)
{
    cJSON *result = handled ? cJSON_Parse(handled) : cJSON_CreateObject();
    if (cJSON_IsObject(result)) {
        // Some handlers leave out the code when everything went well.
        const cJSON *given = get(result, "code");
        if (handled && code == ERR_OK && cJSON_IsNumber(given)) code = given->valueint;
        cJSON_DeleteItemFromObjectCaseSensitive(result, "path");
        cJSON_DeleteItemFromObjectCaseSensitive(result, "code");
        cJSON_DeleteItemFromObjectCaseSensitive(result, "msg");
    }
    // An answer carries the tick of its command, so that the app can put the two together. That goes
    // for a command that is not on the list, too. The answers to the messages of the cloud carry our
    // own clock instead: this is how the app learns it.
    const bool from_the_app = command->kind == CLOUD_KIND_ORDER || command->kind == CLOUD_KIND_UNKNOWN;
    const uint64_t tick = from_the_app ? command->tick : now;
    return print_and_delete(result, cJSON_IsObject(result) && cJSON_AddStringToObject(result, "path", command->path) &&
                                        set_tick(result, tick) && cJSON_AddNumberToObject(result, "code", code) &&
                                        cJSON_AddStringToObject(result, "msg", err_str(code)));
}
