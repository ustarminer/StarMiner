/*
 * cloud_page.c - the address /api/system/cloud on the web server of the miner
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
 * Only the part that has to do with the web server. What is allowed, and what the texts look like,
 * is in cloud_web.c.
 */

#include "cloud_page.h"

#include <stdlib.h>

#include "cloud_web.h"
#include "esp_log.h"
#include "lwip/sockets.h"
#include "nvs_config.h"

static const char *TAG = "cloud_page";

#define BODY_MAX 128

static esp_err_t refuse(httpd_req_t *req, const char *status, const char *why)
{
    ESP_LOGW(TAG, "%s: %s", status, why);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_sendstr(req, why);
}

/* The web server listens on IPv6 sockets, so an IPv4 address comes in as ::ffff:192.168.1.20. */
static bool get_peer(httpd_req_t *req, uint32_t *address)
{
    struct sockaddr_storage peer = {0};
    socklen_t length = sizeof(peer);
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&peer, &length) != 0) return false;
    if (peer.ss_family == AF_INET) {
        *address = ntohl(((const struct sockaddr_in *)&peer)->sin_addr.s_addr);
        return true;
    }
    const struct sockaddr_in6 *peer6 = (const struct sockaddr_in6 *)&peer;
    if (peer.ss_family != AF_INET6 || !IN6_IS_ADDR_V4MAPPED(&peer6->sin6_addr)) return false;
    *address = ntohl(peer6->sin6_addr.un.u32_addr[3]);
    return true;
}

static bool may_ask(httpd_req_t *req)
{
    char host[128], origin[136];
    uint32_t peer;
    const esp_err_t host_err = httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host));
    const esp_err_t origin_err = httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin));
    // A header that is too long for these two is not one of ours either.
    if (host_err != ESP_OK || (origin_err != ESP_OK && origin_err != ESP_ERR_NOT_FOUND)) return false;
    return get_peer(req, &peer) && cloud_web_may_ask(peer, host, origin_err == ESP_OK ? origin : NULL);
}

static esp_err_t get_cloud(httpd_req_t *req)
{
    if (!may_ask(req)) return refuse(req, "403 Forbidden", "This page is for the local network only.");
    cloud_view_t view;
    cloud_link_view(&view);
    char *serial_number = nvs_config_get_string(NVS_CONFIG_SN);
    // It takes both, see the table in cloud_miner.c.
    const bool in_app = nvs_config_get_bool(NVS_CONFIG_HTTP_SERVER_BIND_USER) && nvs_config_get_bool(NVS_CONFIG_HTTP_SERVER_REGISTER);
    char *text = cloud_web_describe(&view, serial_number, in_app);
    free(serial_number);
    if (!text) return refuse(req, "500 Internal Server Error", "There is no memory left.");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store"); // there may be a code in it
    const esp_err_t err = httpd_resp_sendstr(req, text);
    free(text);
    return err;
}

static esp_err_t post_cloud(httpd_req_t *req)
{
    if (!may_ask(req)) return refuse(req, "403 Forbidden", "This page is for the local network only.");

    char body[BODY_MAX];
    if (req->content_len == 0 || req->content_len > sizeof(body)) {
        return refuse(req, "400 Bad Request", "The message is empty or too long.");
    }
    size_t length = 0;
    while (length < req->content_len) {
        const int got = httpd_req_recv(req, body + length, req->content_len - length);
        if (got <= 0) return ESP_FAIL; // the browser has gone away; this closes the connection
        length += (size_t)got;
    }
    cloud_press_t press;
    cloud_ticks_t ticks;
    if (!cloud_web_read_action(body, length, &press, &ticks)) {
        return refuse(req, "400 Bad Request", "There is no such action.");
    }
    if (press == CLOUD_PRESS_VERIFY && !ticks.terms) {
        return refuse(req, "400 Bad Request", "Please reload this page, then accept the terms of use.");
    }

    cloud_view_t view;
    cloud_link_view(&view);
    if (!view.started) return refuse(req, "503 Service Unavailable", "The cloud is not running. Please try again in a moment.");
    // These three have to talk to the cloud. Everything else works without a network, too.
    if (!view.network && (press == CLOUD_PRESS_VERIFY || press == CLOUD_PRESS_CONNECT || press == CLOUD_PRESS_RELEASE)) {
        return refuse(req, "409 Conflict", "Connect the miner to your Wi-Fi first.");
    }
    if (!cloud_link_press(press, ticks)) return refuse(req, "503 Service Unavailable", "The miner is busy. Please try again.");

    // The button is pressed, no more than that. What comes of it shows up under GET.
    httpd_resp_set_status(req, "202 Accepted");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"success\":true}");
}

esp_err_t cloud_page_register(httpd_handle_t server)
{
    const httpd_uri_t get = {.uri = "/api/system/cloud", .method = HTTP_GET, .handler = get_cloud};
    const httpd_uri_t post = {.uri = "/api/system/cloud", .method = HTTP_POST, .handler = post_cloud};
    const esp_err_t err = httpd_register_uri_handler(server, &get);
    return err != ESP_OK ? err : httpd_register_uri_handler(server, &post);
}
