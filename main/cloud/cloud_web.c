/*
 * cloud_web.c - what the web page of the miner says about the cloud, and what it may ask for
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
 * The idea is in cloud_web.h.
 */

#include "cloud_web.h"

#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "request_guard.h"

bool cloud_web_may_ask(uint32_t peer, const char *host, const char *origin)
{
    static const char scheme[] = "http://";
    if (!request_guard_ipv4_is_private(peer)) return false;
    // Every browser sends a host, so the page always has one. No host, no buttons.
    if (!host || !*host || !request_guard_host_value_allowed(host, strlen(host))) return false;
    if (!origin) return true;
    return strncasecmp(origin, scheme, sizeof(scheme) - 1) == 0 && strcasecmp(origin + sizeof(scheme) - 1, host) == 0;
}

bool cloud_web_read_action(const char *body, size_t length, cloud_press_t *press, cloud_ticks_t *ticks)
{
    static const struct {
        const char *name;
        cloud_press_t press;
    } actions[] = {{"verify", CLOUD_PRESS_VERIFY},
                   {"cancel", CLOUD_PRESS_CANCEL},
                   {"connect", CLOUD_PRESS_CONNECT},
                   {"disconnect", CLOUD_PRESS_DISCONNECT},
                   {"release", CLOUD_PRESS_RELEASE},
                   {"allow-pools", CLOUD_PRESS_ALLOW_POOLS},
                   {"lock-pools", CLOUD_PRESS_LOCK_POOLS}};

    *ticks = (cloud_ticks_t){0};
    // The text has to end with the body: no second text behind it, and no zero in the middle.
    if (!body || memchr(body, '\0', length)) return false;
    // The page sends one flat object, so there is exactly one opening bracket. Anything else is turned away
    // before cJSON gets to see it.
    size_t brackets = 0;
    for (size_t i = 0; i < length; i++) brackets += body[i] == '{' || body[i] == '[';
    if (brackets != 1) return false;
    const char *end = NULL;
    cJSON *json = cJSON_ParseWithLengthOpts(body, length, &end, false);
    while (end && end < body + length && strchr(" \t\r\n", *end)) end++;
    if (!cJSON_IsObject(json) || end != body + length) {
        cJSON_Delete(json);
        return false;
    }
    bool ok = true, found = false;
    const cJSON *item;
    cJSON_ArrayForEach(item, json) {
        if (strcmp(item->string, "action") == 0 && cJSON_IsString(item) && !found) {
            for (size_t i = 0; i < sizeof(actions) / sizeof(actions[0]) && !found; i++) {
                found = strcmp(item->valuestring, actions[i].name) == 0;
                if (found) *press = actions[i].press;
            }
            ok = ok && found;
        } else if (strcmp(item->string, "news") == 0 && cJSON_IsBool(item)) {
            ticks->news = cJSON_IsTrue(item);
        } else if (strcmp(item->string, "terms") == 0 && cJSON_IsNumber(item) && item->valuedouble >= 1 && item->valuedouble <= 999) {
            ticks->terms = (uint16_t)item->valuedouble;
        } else {
            ok = false; // a name that we do not know, or one that came twice
        }
    }
    cJSON_Delete(json);
    return ok && found;
}

char *cloud_web_describe(const cloud_view_t *view, const char *serial_number, bool in_app)
{
    static const char *const modes[] = {
        [CLOUD_OFF] = "off", [CLOUD_WORKING] = "working", [CLOUD_VERIFYING] = "verifying", [CLOUD_RELEASING] = "releasing"};
    cJSON *json = cJSON_CreateObject();
    const bool ok = cJSON_AddBoolToObject(json, "available", view->started) &&
                    cJSON_AddBoolToObject(json, "network", view->network) &&
                    cJSON_AddStringToObject(json, "mode", modes[view->mode]) &&
                    cJSON_AddBoolToObject(json, "on", view->on) &&
                    cJSON_AddBoolToObject(json, "online", view->online) &&
                    cJSON_AddStringToObject(json, "developer", view->developer) &&
                    cJSON_AddStringToObject(json, "reason", cloud_reason_name(view->reason)) &&
                    cJSON_AddStringToObject(json, "result", cloud_reason_name(view->result)) &&
                    cJSON_AddBoolToObject(json, "appWaits", view->app_waits) &&
                    cJSON_AddBoolToObject(json, "poolsAllowed", view->pools) &&
                    cJSON_AddBoolToObject(json, "poolsAsked", view->pools_asked) &&
                    cJSON_AddBoolToObject(json, "unsaved", view->unsaved) &&
                    cJSON_AddStringToObject(json, "link", view->link) &&
                    cJSON_AddStringToObject(json, "code", view->code) &&
                    cJSON_AddNumberToObject(json, "seconds", view->seconds) &&
                    cJSON_AddNumberToObject(json, "retry", view->retry) &&
                    cJSON_AddStringToObject(json, "serialNumber", serial_number ? serial_number : "") &&
                    cJSON_AddBoolToObject(json, "inApp", in_app);
    char *text = ok ? cJSON_PrintUnformatted(json) : NULL;
    cJSON_Delete(json);
    return text;
}
