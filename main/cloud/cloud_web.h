/*
 * cloud_web.h - what the web page of the miner says about the cloud, and what it may ask for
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
 * The web page talks to one address, /api/system/cloud. GET returns the state, POST presses a
 * button. The functions here do the thinking and know nothing about the web server, so they can be
 * tested on a computer. The other half is in cloud_page.c.
 *
 *     GET   {"available": true, "network": true, "mode": "verifying", "on": false, "online": false,
 *            "developer": "", "reason": "confirm", "result": "", "appWaits": false,
 *            "poolsAllowed": false, "poolsAsked": false, "unsaved": false, "link": "https://github.com/login/device",
 *            "code": "WDJB-MJHT", "seconds": 871, "retry": 0, "serialNumber": "EXAMPLE-601A-0042", "inApp": false}
 *
 *     POST  {"action": "verify", "news": false, "terms": 1}
 *           {"action": "cancel"}, or "connect", "disconnect", "release", "allow-pools", "lock-pools"
 */

#ifndef CLOUD_WEB_H
#define CLOUD_WEB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cloud_link.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * May this request touch the cloud?
 *
 * These buttons decide who the miner belongs to, so they are for people at home, sitting in front
 * of the page of the miner. Three questions, and all of them need a yes:
 *
 *   - Does it come from the local network? `peer` is the IPv4 address in host byte order.
 *   - Does it ask for the miner by its address or by a local name? Some web sites give their own
 *     name the address of your miner for a moment (DNS rebinding), and then the browser believes
 *     that the miner is a part of that site. The name in the header gives them away.
 *   - Was it our own page that sent it? A browser adds the address of the page to every request
 *     that could change something. Another page in the next tab has another address.
 *
 * `host` and `origin` are the headers, NULL when there is none. Programs like curl do not send an
 * origin, and that is fine: they are not a page that somebody has lured you to.
 */
bool cloud_web_may_ask(uint32_t peer, const char *host, const char *origin);

/* Reads the body of a POST. False when it is anything but one of the lines above. */
bool cloud_web_read_action(const char *body, size_t length, cloud_press_t *press, cloud_ticks_t *ticks);

/* The answer to a GET, to be freed with free(). `in_app` says whether the app has this miner. */
char *cloud_web_describe(const cloud_view_t *view, const char *serial_number, bool in_app);

#ifdef __cplusplus
}
#endif

#endif /* CLOUD_WEB_H */
