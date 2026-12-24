/*
 * test_cloud_web.c - who may press the buttons on the web page, and what a button is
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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "cloud_web.h"

static int checks, failures;

#define CHECK(condition)                                              \
    do {                                                              \
        checks++;                                                     \
        if (!(condition)) {                                           \
            printf("line %d is wrong: %s\n", __LINE__, #condition);   \
            if (++failures == 20) exit(1); /* enough to start with */ \
        }                                                             \
    } while (0)

#define IP(a, b, c, d) ((uint32_t)(a) << 24 | (b) << 16 | (c) << 8 | (d))

static void test_who_may_ask(void)
{
    const uint32_t home = IP(192, 168, 1, 7);
    // The page of the miner, opened by address, by name, and on another port.
    CHECK(cloud_web_may_ask(home, "192.168.1.20", "http://192.168.1.20"));
    CHECK(cloud_web_may_ask(home, "bitaxe.local", "http://bitaxe.local"));
    CHECK(cloud_web_may_ask(home, "Bitaxe.Local", "HTTP://bitaxe.local"));
    CHECK(cloud_web_may_ask(home, "bitaxe", "http://bitaxe"));
    CHECK(cloud_web_may_ask(home, "192.168.1.20:8080", "http://192.168.1.20:8080"));
    // A browser that reads the page again, or a script at home: no origin.
    CHECK(cloud_web_may_ask(home, "192.168.1.20", NULL));
    CHECK(cloud_web_may_ask(IP(10, 0, 0, 5), "10.0.0.9", NULL));
    CHECK(cloud_web_may_ask(IP(172, 16, 0, 5), "172.31.0.9", NULL));

    // Somebody from outside.
    CHECK(!cloud_web_may_ask(IP(203, 0, 113, 7), "192.168.1.20", "http://192.168.1.20"));
    CHECK(!cloud_web_may_ask(IP(172, 32, 0, 5), "192.168.1.20", NULL));
    CHECK(!cloud_web_may_ask(0, "192.168.1.20", NULL));
    // Another page in the same browser: a web site, a second miner, a file, a page that hides.
    CHECK(!cloud_web_may_ask(home, "192.168.1.20", "https://evil.example"));
    CHECK(!cloud_web_may_ask(home, "192.168.1.20", "http://evil.example"));
    CHECK(!cloud_web_may_ask(home, "192.168.1.20", "http://192.168.1.21"));
    CHECK(!cloud_web_may_ask(home, "192.168.1.20", "http://192.168.1.20.evil.example"));
    CHECK(!cloud_web_may_ask(home, "192.168.1.20", "http://192.168.1.2"));
    CHECK(!cloud_web_may_ask(home, "192.168.1.20", "http://192.168.1.20:81"));
    CHECK(!cloud_web_may_ask(home, "192.168.1.20", "https://192.168.1.20"));
    CHECK(!cloud_web_may_ask(home, "192.168.1.20", "null"));
    CHECK(!cloud_web_may_ask(home, "192.168.1.20", ""));
    // A web site that has given its own name the address of the miner. Host and origin fit together,
    // and it is still not us.
    CHECK(!cloud_web_may_ask(home, "evil.example", "http://evil.example"));
    CHECK(!cloud_web_may_ask(home, "evil.example", NULL));
    CHECK(!cloud_web_may_ask(home, "bitaxe.local.evil.example", "http://bitaxe.local.evil.example"));
    // No host at all.
    CHECK(!cloud_web_may_ask(home, "", NULL) && !cloud_web_may_ask(home, NULL, NULL));
    CHECK(!cloud_web_may_ask(home, "", "http://") && !cloud_web_may_ask(home, NULL, "http://192.168.1.20"));
}

static bool reads_ticks(const char *body, cloud_press_t expected, bool expected_news, unsigned expected_terms)
{
    cloud_press_t press = (cloud_press_t)77;
    cloud_ticks_t ticks = {.news = !expected_news, .terms = 77};
    // A copy without the zero at the end, the way it comes from the network.
    const size_t length = strlen(body);
    char *copy = malloc(length ? length : 1);
    memcpy(copy, body, length);
    const bool ok = cloud_web_read_action(copy, length, &press, &ticks);
    free(copy);
    return ok && press == expected && ticks.news == expected_news && ticks.terms == expected_terms;
}

static bool reads(const char *body, cloud_press_t expected, bool expected_news)
{
    return reads_ticks(body, expected, expected_news, 0);
}

static bool refuses(const char *body)
{
    cloud_press_t press;
    cloud_ticks_t ticks;
    return !cloud_web_read_action(body, strlen(body), &press, &ticks);
}

static int pieces; // of memory that cJSON has asked for

static void *count_pieces(size_t size)
{
    pieces++;
    return malloc(size);
}

static void test_actions(void)
{
    CHECK(reads("{\"action\":\"verify\",\"news\":true}", CLOUD_PRESS_VERIFY, true));
    CHECK(reads("{\"news\":true,\"action\":\"verify\"}", CLOUD_PRESS_VERIFY, true));
    CHECK(reads(" {\"action\":\"verify\"}\r\n", CLOUD_PRESS_VERIFY, false));
    // The terms of use: the page of the miner turns the owner away when there is no version, see cloud_page.c.
    CHECK(reads_ticks("{\"action\":\"verify\",\"news\":false,\"terms\":1}", CLOUD_PRESS_VERIFY, false, 1));
    CHECK(reads_ticks("{\"terms\":999,\"action\":\"verify\",\"news\":true}", CLOUD_PRESS_VERIFY, true, 999));
    CHECK(reads("{\"action\":\"cancel\"}", CLOUD_PRESS_CANCEL, false));
    CHECK(reads("{\"action\":\"connect\"}", CLOUD_PRESS_CONNECT, false));
    CHECK(reads("{\"action\":\"disconnect\"}", CLOUD_PRESS_DISCONNECT, false));
    CHECK(reads("{\"action\":\"release\"}", CLOUD_PRESS_RELEASE, false));
    CHECK(reads("{\"action\":\"allow-pools\"}", CLOUD_PRESS_ALLOW_POOLS, false));
    CHECK(reads("{\"action\":\"lock-pools\"}", CLOUD_PRESS_LOCK_POOLS, false));

    static const char *const nonsense[] = {
        "", " ", "{}", "[]", "\"verify\"", "null", "{\"action\":\"\"}", "{\"action\":\"Verify\"}", "{\"action\":\"pair\"}",
        "{\"action\":1}", "{\"action\":null}", "{\"action\":[\"verify\"]}", "{\"Action\":\"verify\"}",
        "{\"action\":\"verify\",\"action\":\"release\"}", "{\"action\":\"verify\",\"news\":1}", "{\"action\":\"verify\",\"more\":1}",
        "{\"action\":\"verify\",\"terms\":0}", "{\"action\":\"verify\",\"terms\":1000}", "{\"action\":\"verify\",\"terms\":-1}",
        "{\"action\":\"verify\",\"terms\":true}", "{\"action\":\"verify\",\"terms\":\"1\"}", "{\"action\":\"verify\",\"terms\":null}",
        "{\"news\":true}", "{\"action\":\"verify\"", "{\"action\":\"verify\"}x", "{\"action\":\"verify\"}{}", "action=verify"};
    for (size_t i = 0; i < sizeof(nonsense) / sizeof(nonsense[0]); i++) {
        CHECK(refuses(nonsense[i]));
    }
    // Brackets, more than the stack of a task has room for. This computer has a large stack and would
    // not mind, so "refused" is not enough here: the parser must not have started at all.
    static cJSON_Hooks hooks = {.malloc_fn = count_pieces, .free_fn = free};
    cJSON_InitHooks(&hooks);
    static char deep[100000];
    memset(deep, '[', sizeof(deep) - 1);
    CHECK(refuses(deep) && pieces == 0);
    memcpy(deep, "{\"action\":", 10);
    CHECK(refuses(deep) && pieces == 0);
    CHECK(refuses("{\"action\":1}") && pieces > 0); // the counter works
    cJSON_InitHooks(NULL);
    CHECK(refuses("{\"action\":\"verify[\"}") && refuses("{\"action\":\"verify\",\"news\":{}}"));

    cloud_press_t press;
    cloud_ticks_t ticks;
    CHECK(!cloud_web_read_action(NULL, 0, &press, &ticks));
    const char hidden[] = "{\"action\":\"verify\"}\0{\"action\":\"release\"}"; // something behind a zero
    CHECK(!cloud_web_read_action(hidden, sizeof(hidden) - 1, &press, &ticks));
    CHECK(!cloud_web_read_action(hidden, 20, &press, &ticks)); // or only the zero
    CHECK(cloud_web_read_action(hidden, 19, &press, &ticks));
}

static void test_description(void)
{
    cloud_view_t view = {0};
    char *text = cloud_web_describe(&view, NULL, false);
    CHECK(text && strcmp(text, "{\"available\":false,\"network\":false,\"mode\":\"off\",\"on\":false,\"online\":false,\"developer\":\"\","
                               "\"reason\":\"\",\"result\":\"\",\"appWaits\":false,\"poolsAllowed\":false,\"poolsAsked\":false,\"unsaved\":false,"
                               "\"link\":\"\",\"code\":\"\",\"seconds\":0,\"retry\":0,"
                               "\"serialNumber\":\"\",\"inApp\":false}") == 0);
    free(text);
    view = (cloud_view_t){.started = true, .network = true, .mode = CLOUD_VERIFYING, .reason = CLOUD_REASON_CONFIRM,
                          .result = CLOUD_REASON_NONE, .app_waits = true, .pools_asked = true, .seconds = 871, .link = "https://github.com/login/device",
                          .code = "WDJB-MJHT"};
    text = cloud_web_describe(&view, "EXAMPLE-601A-0042", true);
    CHECK(text && strcmp(text, "{\"available\":true,\"network\":true,\"mode\":\"verifying\",\"on\":false,\"online\":false,\"developer\":\"\","
                               "\"reason\":\"confirm\",\"result\":\"\",\"appWaits\":true,\"poolsAllowed\":false,\"poolsAsked\":true,\"unsaved\":false,"
                               "\"link\":\"https://github.com/login/device\","
                               "\"code\":\"WDJB-MJHT\",\"seconds\":871,\"retry\":0,\"serialNumber\":\"EXAMPLE-601A-0042\","
                               "\"inApp\":true}") == 0);
    free(text);
    view = (cloud_view_t){.pools = true, .unsaved = true};
    text = cloud_web_describe(&view, NULL, false);
    CHECK(text && strstr(text, "\"poolsAllowed\":true,\"poolsAsked\":false,\"unsaved\":true"));
    free(text);
}

int main(void)
{
    test_who_may_ask();
    test_actions();
    test_description();
    printf("cloud_web: %d checks, %d wrong\n", checks, failures);
    return failures != 0;
}
