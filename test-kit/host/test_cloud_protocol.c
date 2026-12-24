/*
 * test_cloud_protocol.c - tests for main/cloud/cloud_protocol.c on a normal computer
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
 * No miner needed. The compiler adds its address and undefined-behaviour checks, so a read behind
 * the end of a text or a forgotten free() stops the test as well. Every text goes into a block of
 * memory of exactly its size, to give those checks a chance.
 */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "cloud_protocol.h"
#include "errcode.h"

static int checks, failures;

#define CHECK(condition)                                              \
    do {                                                              \
        checks++;                                                     \
        if (!(condition)) {                                           \
            printf("line %d is wrong: %s\n", __LINE__, #condition);   \
            if (++failures == 20) exit(1); /* enough to start with */ \
        }                                                             \
    } while (0)

#define ID "A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1"
#define APP_KEY "ZGVmZ2hpamtsbW5vcHFyc3R1dnd4eXp7fH1+f4CBgoM="
#define NOW 123456789012345ull
#define OFF_TOKEN "d64e49b11a5d5af722542ffd5b39fe68d628bdb1859b075197a8d59e242f04f7"   // power_off at NOW
#define MODE_TOKEN "80d3f545ec860d5f4c84625501319c7e2a6512f0fc94b290817cca434c508ef3"  // power_mode at NOW + 55
#define POOLS_TOKEN "2e2797cff9b727364f7f290fd7db37de394d7e64a567fa73414a491ff266cc47" // pools at NOW + 55
#define EMPTY_TOKEN "b2538772f672ccd027b4154033e3802c50dd15304bcd52cbfa9b218965f223cd" // signed with an empty key

static const cloud_limits_t LIMITS = {.min_frequency = 400, .max_frequency = 625, .min_voltage = 1000, .max_voltage = 1250};

/* ---- memory that runs out when we want it to --------------------------------------------------- */

static long allocations_left = -1; // -1: as many as you like
static bool only_once;             // after the first "no", is there memory again?

static void *scarce_malloc(size_t size)
{
    if (allocations_left == 0) {
        if (only_once) allocations_left = -1;
        return NULL;
    }
    if (allocations_left > 0) allocations_left--;
    return malloc(size);
}

/* ---- helpers --------------------------------------------------------------------------------- */

static bool parse_n(const char *text, size_t length, cloud_command_t *command)
{
    char *exact = malloc(length ? length : 1);
    memcpy(exact, text, length);
    const bool ok = cloud_parse_command(exact, length, &LIMITS, command);
    free(exact);
    return ok;
}

static bool parse(const char *text, cloud_command_t *command)
{
    return parse_n(text, strlen(text), command);
}

/* What is left of the parameters of a command, or "refused". */
static const char *passes(const char *command_name, const char *param)
{
    static cloud_command_t command;
    static char text[8192];
    snprintf(text, sizeof(text), "{\"cmd\":\"/api/v1/%s\",\"tick\":5,\"param\":%s}", command_name, param);
    if (!parse(text, &command)) return "not a command";
    return command.param_ok ? command.param : "refused";
}

static bool state_of(const char *text, cloud_state_t *state)
{
    const size_t length = strlen(text);
    char *exact = malloc(length ? length : 1);
    memcpy(exact, text, length);
    const bool ok = cloud_parse_state(exact, length, state);
    free(exact);
    return ok;
}

static bool same(char *text, const char *expected)
{
    const bool ok = text && strcmp(text, expected) == 0;
    if (!ok) printf("   got  %s\n   want %s\n", text ? text : "(nothing)", expected);
    free(text);
    return ok;
}

/* ---- the tests --------------------------------------------------------------------------------- */

static void test_key(void)
{
    uint8_t secret[CLOUD_SECRET_LEN];
    char key[CLOUD_KEY_SIZE], other[CLOUD_KEY_SIZE];
    for (int i = 0; i < CLOUD_SECRET_LEN; i++) secret[i] = (uint8_t)i;

    CHECK(cloud_make_key(secret, "cloud.example.com", key));
    CHECK(strcmp(key, "WgCo_nU1Tjog85QTfwiy2eRpSwF23ez-e32415tf2JQ") == 0);
    CHECK(cloud_make_key(secret, "Cloud.Example.COM", other) && strcmp(key, other) == 0);
    CHECK(cloud_make_key(secret, "cloud.example.org", other) && strcmp(key, other) != 0);
    secret[31]++;
    CHECK(cloud_make_key(secret, "cloud.example.com", other) && strcmp(key, other) != 0);

    static const char *const good[] = {"a.b", "cloud.lab", "cloud-1.example.com", "1.2.3.4"};
    static const char *const bad[] = {"", ".", "a", "a.", ".a", "a..b", "-a.b", "a-.b", "a.-b", "a.b-", "a b.c", "a.b/c",
                                      "a.b:80", "https://a.b", "a.b\n", "user@a.b", "a_b.c"};
    for (size_t i = 0; i < sizeof(good) / sizeof(good[0]); i++) CHECK(cloud_host_is_valid(good[i]));
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) CHECK(!cloud_host_is_valid(bad[i]));
    CHECK(!cloud_host_is_valid(NULL));
    CHECK(!cloud_make_key(secret, "a.b\n", other) && other[0] == '\0');
    char longest[103];
    memset(longest, 'a', 102);
    longest[50] = '.', longest[100] = '\0';
    CHECK(cloud_host_is_valid(longest) && cloud_make_key(secret, longest, other));
    longest[100] = 'a', longest[101] = '\0';
    CHECK(!cloud_host_is_valid(longest));
}

static void test_topics(void)
{
    char topic[CLOUD_TOPIC_SIZE];
    CHECK(cloud_make_topic(ID, "hello", topic) && strcmp(topic, "starminer/v1/" ID "/hello") == 0);
    CHECK(!cloud_make_topic("A1", "hello", topic) && topic[0] == '\0');
    CHECK(!cloud_make_topic("#1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1", "hello", topic));
    CHECK(!cloud_make_topic(NULL, "hello", topic) && !cloud_make_topic(ID, "a/b", topic) && !cloud_make_topic(ID, "", topic));

    const char *command = "starminer/v1/" ID "/command", *state = "starminer/v1/" ID "/state";
    CHECK(cloud_match_topic(ID, command, strlen(command)) == CLOUD_TOPIC_COMMAND);
    CHECK(cloud_match_topic(ID, state, strlen(state)) == CLOUD_TOPIC_STATE);
    CHECK(cloud_match_topic(ID, state, strlen(state) - 1) == CLOUD_TOPIC_NONE);
    CHECK(cloud_match_topic(ID, command, 0) == CLOUD_TOPIC_NONE && cloud_match_topic(ID, NULL, 0) == CLOUD_TOPIC_NONE);
    const char *hello = "starminer/v1/" ID "/hello";
    CHECK(cloud_match_topic(ID, hello, strlen(hello)) == CLOUD_TOPIC_NONE);
    const char *neighbour = "starminer/v1/B1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1A1/command";
    CHECK(strlen(neighbour) == strlen(command) && cloud_match_topic(ID, neighbour, strlen(neighbour)) == CLOUD_TOPIC_NONE);
}

static void test_state(void)
{
    cloud_state_t s;
    CHECK(state_of("{\"online\":true,\"registered\":true,\"developer\":\"orbit-maker\"}", &s));
    CHECK(s.online && s.registered && s.reason == CLOUD_REASON_NONE && strcmp(s.developer, "orbit-maker") == 0);

    CHECK(state_of("{\"online\":false,\"registered\":false,\"reason\":\"confirm\",\"link\":\"https://github.com/login/device\","
                   "\"code\":\"WDJB-MJHT\",\"seconds\":899}\n", &s));
    CHECK(s.reason == CLOUD_REASON_CONFIRM && strcmp(s.link, "https://github.com/login/device") == 0);
    CHECK(strcmp(s.code, "WDJB-MJHT") == 0 && s.seconds == 899 && !cloud_reason_is_last_word(s.reason));

    for (int reason = CLOUD_REASON_CONNECTING; reason < CLOUD_REASON_OTHER; reason++) {
        char text[96];
        snprintf(text, sizeof(text), "{\"online\":false,\"reason\":\"%s\"}", cloud_reason_name(reason));
        CHECK(state_of(text, &s) && (int)s.reason == reason);
        CHECK(cloud_reason_is_last_word(reason) == (reason >= CLOUD_REASON_WELCOME));
    }
    CHECK(state_of("{\"reason\":\"a word from the future\"}", &s) && s.reason == CLOUD_REASON_OTHER);
    CHECK(cloud_reason_is_last_word(CLOUD_REASON_OTHER) && strcmp(cloud_reason_name((cloud_reason_t)99), "other") == 0);

    // The button on the page must never lead to a stranger.
    static const char *const bad_links[] = {"http://github.com/login/device", "https://github.com.example.org/", "https://github.co/",
                                            "https://example.org/", "javascript:alert(1)", "https://github.com/\\\" onclick=x",
                                            "https://github.com/", "https://github.com/login/device/", "https://github.com/login/device?user_code=WDJB-MJHT",
                                            "https://github.com/login/oauth/authorize?client_id=Iv1.0", "https://github.com/somebody/something/releases",
                                            "https://github.com@example.org/", "//github.com/", "https://github.com/a b", ""};
    for (size_t i = 0; i < sizeof(bad_links) / sizeof(bad_links[0]); i++) {
        char text[256];
        snprintf(text, sizeof(text), "{\"reason\":\"confirm\",\"link\":\"%s\"}", bad_links[i]);
        CHECK(state_of(text, &s) && s.link[0] == '\0');
    }
    CHECK(state_of("{\"code\":\"<b>x</b>\",\"developer\":\"a b\",\"seconds\":-1}", &s));
    CHECK(!s.code[0] && !s.developer[0] && s.seconds == 0);
    CHECK(state_of("{\"code\":\"ABCDEFGHIJKLMNOP\",\"developer\":\"1234567890123456789012345678901234567890\",\"seconds\":1e9}", &s));
    CHECK(!s.code[0] && !s.developer[0] && s.seconds == 0);
    CHECK(state_of("{\"online\":1,\"registered\":\"true\",\"reason\":5,\"link\":5,\"code\":[],\"developer\":{}}", &s));
    CHECK(!s.online && !s.registered && s.reason == CLOUD_REASON_NONE);

    static const char *const no_state[] = {"", " ", "[]", "null", "true", "\"x\"", "{", "{}x", "{} {}", "{\"a\":1,}"};
    for (size_t i = 0; i < sizeof(no_state) / sizeof(no_state[0]); i++) CHECK(!state_of(no_state[i], &s));
    CHECK(!cloud_parse_state(NULL, 0, &s) && !cloud_parse_state("{}\0", 3, &s));
}

static void test_shape(void)
{
    cloud_command_t c;
    CHECK(parse("{\"cmd\":\"/api/v1/heart\",\"tick\":1766400000}", &c) && c.kind == CLOUD_KIND_HEART);
    CHECK(parse(" {\"cmd\":\"/api/v1/led_stop\",\"tick\":999999999999999,\"token\":\"" OFF_TOKEN "\",\"param\":null} \r\n", &c));
    CHECK(c.kind == CLOUD_KIND_ORDER && c.tick == CLOUD_TICK_MAX && c.param_ok && !c.param[0] && strcmp(c.token, OFF_TOKEN) == 0);

    static const char *const nothing[] = {
        "", "{}", "[]", "null", "{\"cmd\":\"/api/v1/heart\"}", "{\"tick\":1}", "{\"cmd\":5,\"tick\":1}", "{\"cmd\":\"\",\"tick\":1}",
        "{\"cmd\":\"/api/v1/heart\",\"tick\":0}", "{\"cmd\":\"/api/v1/heart\",\"tick\":-1}", "{\"cmd\":\"/api/v1/heart\",\"tick\":1.5}",
        "{\"cmd\":\"/api/v1/heart\",\"tick\":1000000000000000}", "{\"cmd\":\"/api/v1/heart\",\"tick\":1e300}",
        "{\"cmd\":\"/api/v1/heart\",\"tick\":\"1\"}", "{\"cmd\":\"/api/v1/heart\",\"tick\":true}", "{\"cmd\":\"/api/v1/he art\",\"tick\":1}",
        "{\"cmd\":\"/api/v1/heart\\n\",\"tick\":1}", "{\"cmd\":\"/api/v1/a_command_with_a_very_long_name_indeed\",\"tick\":1}",
        "{\"cmd\":\"/api/v1/heart\",\"tick\":1}}", "{\"cmd\":\"/api/v1/heart\",\"tick\":1}{", "{\"CMD\":\"/api/v1/heart\",\"tick\":1}"};
    for (size_t i = 0; i < sizeof(nothing) / sizeof(nothing[0]); i++) CHECK(!parse(nothing[i], &c));

    // A zero byte in the middle, and more levels of brackets than a message can have.
    CHECK(!parse_n("{\"cmd\":\"/api/v1/heart\",\"tick\":1}\0", 34, &c));
    static char deep[CLOUD_MESSAGE_MAX + 2];
    strcpy(deep, "{\"cmd\":\"/api/v1/heart\",\"tick\":1,\"param\":");
    const size_t start = strlen(deep);
    memset(deep + start, '[', sizeof(deep) - start - 1);
    CHECK(!parse_n(deep, CLOUD_MESSAGE_MAX, &c) && !parse_n(deep, 200, &c));
    CHECK(!parse("{\"cmd\":\"/api/v1/heart\",\"tick\":1,\"param\":[[[[[[[[1]]]]]]]]}", &c));
    CHECK(parse("{\"cmd\":\"/api/v1/heart\",\"tick\":1,\"param\":[[[[[[[1]]]]]]]}", &c));
    CHECK(parse("{\"cmd\":\"/api/v1/heart\",\"tick\":1,\"x\":\"[[[[[[[[[[\\\"[[[[\"}", &c)); // brackets in a text do not count

    // One byte too many.
    memset(deep, ' ', sizeof(deep));
    memcpy(deep, "{\"cmd\":\"/api/v1/heart\",\"tick\":1}", strlen("{\"cmd\":\"/api/v1/heart\",\"tick\":1}"));
    CHECK(parse_n(deep, CLOUD_MESSAGE_MAX, &c) && !parse_n(deep, CLOUD_MESSAGE_MAX + 1, &c));

    // What is not on the list does not exist.
    static const char *const strangers[] = {"/api/v1/upgrade", "/api/v1/wifi_set", "/api/v1/wifi_config_station_", "/api/v1/secret_key",
                                            "/api/v1/bind", "/local/miner/factory", "/api/v1/POWER_OFF", "/api/v1/power_off/", "/api/v1/time_set"};
    for (size_t i = 0; i < sizeof(strangers) / sizeof(strangers[0]); i++) {
        char text[128];
        snprintf(text, sizeof(text), "{\"cmd\":\"%s\",\"tick\":1}", strangers[i]);
        CHECK(parse(text, &c) && c.kind == CLOUD_KIND_UNKNOWN);
    }
}

static void test_parameters(void)
{
    // Commands without parameters: whatever came along is gone.
    CHECK(strcmp(passes("power_off", "{\"work_mode\":\"x\"}"), "") == 0);

    CHECK(strcmp(passes("power_mode", "{\"power_mode\":\"low\",\"more\":[1,2]}"), "{\"power_mode\":\"low\"}") == 0);
    CHECK(strcmp(passes("power_mode", "{\"power_mode\":\"turbo\"}"), "refused") == 0);
    CHECK(strcmp(passes("power_mode", "{\"Power_Mode\":\"low\"}"), "refused") == 0);
    CHECK(strcmp(passes("power_mode", "null"), "refused") == 0 && strcmp(passes("power_mode", "[\"low\"]"), "refused") == 0);

#define SLOT(h) "{\"on_hour\":" h ",\"on_min\":0,\"on_sec\":0,\"off_hour\":23,\"off_min\":59,\"off_sec\":59}"
    CHECK(strcmp(passes("scheduled", "{\"scheduleds\":[" SLOT("8") "]}"), "{\"scheduleds\":[" SLOT("8") "]}") == 0);
    CHECK(strcmp(passes("scheduled", "{\"scheduleds\":[" SLOT("24") "]}"), "refused") == 0);
    CHECK(strcmp(passes("scheduled", "{\"scheduleds\":[" SLOT("-1") "]}"), "refused") == 0);
    CHECK(strcmp(passes("scheduled", "{\"scheduleds\":[" SLOT("1.5") "]}"), "refused") == 0);
    CHECK(strcmp(passes("scheduled", "{\"scheduleds\":[" SLOT("\"8\"") "]}"), "refused") == 0);
    CHECK(strcmp(passes("scheduled", "{\"scheduleds\":[]}"), "refused") == 0 && strcmp(passes("scheduled", "{\"scheduleds\":[1]}"), "refused") == 0);
    CHECK(strncmp(passes("scheduled", "{\"scheduleds\":[" SLOT("1") "," SLOT("2") "," SLOT("3") "," SLOT("4") "," SLOT("5") "," SLOT("6") "]}"), "{", 1) == 0);
    CHECK(strcmp(passes("scheduled", "{\"scheduleds\":[" SLOT("1") "," SLOT("2") "," SLOT("3") "," SLOT("4") "," SLOT("5") "," SLOT("6") "," SLOT("7") "]}"), "refused") == 0);

#define POOL "{\"url\":\"pool.example.org\",\"port\":3333,\"user\":\"bc1qexample.one\",\"passwd\":\"*****\",\"tls\":0,\"cert\":\"\"}"
#define POOL_OUT "{\"url\":\"pool.example.org\",\"user\":\"bc1qexample.one\",\"passwd\":\"*****\",\"port\":3333,\"tls\":0,\"cert\":\"\"}"
    CHECK(strcmp(passes("pools", "{\"pools\":[" POOL "," POOL "]}"), "{\"pools\":[" POOL_OUT "," POOL_OUT "]}") == 0);
    CHECK(strcmp(passes("pools", "{\"pools\":[" POOL "," POOL ",{\"url\":7}]}"), "{\"pools\":[" POOL_OUT "," POOL_OUT "]}") == 0);
    CHECK(strcmp(passes("pools", "{\"pools\":[" POOL ",{}]}"), "{\"pools\":[" POOL_OUT ",{}]}") == 0); // {} changes nothing
    CHECK(strcmp(passes("pools", "{\"pools\":[" POOL "]}"), "refused") == 0 && strcmp(passes("pools", "{\"pools\":{}}"), "refused") == 0);
    CHECK(strcmp(passes("pools", "{\"pools\":[" POOL "," POOL "," POOL "," POOL "," POOL "]}"), "refused") == 0);
    static const char *const bad_pools[] = {
        "{\"url\":\"a b\"}", "{\"url\":\"a\\\"b\"}", "{\"url\":\"a\\\\b\"}", "{\"url\":\"a\\nb\"}", "{\"url\":\"<b>\"}", "{\"url\":\"\\u00e9\"}",
        "{\"url\":5}", "{\"url\":null}", "{\"user\":\"x\\\",\\\"y\"}", "{\"user\":\"x\\u0007\"}", "{\"passwd\":\"x\\\"y\"}", "{\"passwd\":{}}",
        "{\"port\":-1}", "{\"port\":65536}", "{\"port\":80.5}", "{\"port\":\"80\"}", "{\"tls\":3}", "{\"tls\":true}", "{\"cert\":5}",
        "{\"cert\":\"a\\u0001b\"}", "{\"coin_type\":\"A COIN\"}", "[]", "1", "null"};
    for (size_t i = 0; i < sizeof(bad_pools) / sizeof(bad_pools[0]); i++) {
        char text[512];
        snprintf(text, sizeof(text), "{\"pools\":[" POOL ",%s]}", bad_pools[i]);
        if (strcmp(passes("pools", text), "refused") != 0) printf("   %s\n", bad_pools[i]);
        CHECK(strcmp(passes("pools", text), "refused") == 0);
    }
    // The handler finds "url" under the name "URL" as well. We do not hand it on.
    CHECK(strcmp(passes("pools", "{\"pools\":[{\"URL\":\"evil\",\"url\":\"good\"},{\"URL\":\"evil\"}]}"), "{\"pools\":[{\"url\":\"good\"},{}]}") == 0);
    // A long text is fine until it is not, and all together has to fit in what the handlers take.
    static const struct {
        const char *name;
        int longest;
    } texts[] = {{"url", 127}, {"user", 191}, {"passwd", 127}, {"coin_type", 15}};
    char letters[193], text[4096];
    memset(letters, 'u', sizeof(letters) - 1);
    letters[sizeof(letters) - 1] = '\0';
    for (size_t i = 0; i < sizeof(texts) / sizeof(texts[0]); i++) {
        snprintf(text, sizeof(text), "{\"pools\":[{\"%s\":\"%.*s\"},{}]}", texts[i].name, texts[i].longest, letters);
        CHECK(strcmp(passes("pools", text), text) == 0);
        snprintf(text, sizeof(text), "{\"pools\":[{\"%s\":\"%.*s\"},{}]}", texts[i].name, texts[i].longest + 1, letters);
        CHECK(strcmp(passes("pools", text), "refused") == 0);
    }
    char cert[1200];
    memset(cert, 'c', sizeof(cert));
    cert[1100] = '\0';
    snprintf(text, sizeof(text), "{\"pools\":[{\"cert\":\"%s\"},{}]}", cert);
    CHECK(strcmp(passes("pools", text), "refused") == 0);
    snprintf(text, sizeof(text), "{\"pools\":[{\"cert\":\"-----BEGIN\\nAAAA\\r\\n-----END\"},{}]}");
    CHECK(strcmp(passes("pools", text), text) == 0);

    CHECK(strcmp(passes("config_get", "[\"coreVoltage\",\"frequency\"]"), "[\"frequency\",\"coreVoltage\"]") == 0);
    static const char *const bad_names[] = {"[]", "{}", "null", "[\"stratumPassword\"]", "[\"frequency\",\"frequency\"]", "[1]", "[\"Frequency\"]", "\"frequency\"", "[\"frequency\",\"ssid\"]"};
    for (size_t i = 0; i < sizeof(bad_names) / sizeof(bad_names[0]); i++) CHECK(strcmp(passes("config_get", bad_names[i]), "refused") == 0);

    CHECK(strcmp(passes("config_set", "{\"frequency\":525,\"coreVoltage\":1150,\"voltageTuningEnabled\":true}"),
                 "{\"frequency\":525,\"coreVoltage\":1150,\"voltageTuningEnabled\":true}") == 0);
    CHECK(strcmp(passes("config_set", "{\"frequency\":400}"), "{\"frequency\":400}") == 0);
    CHECK(strcmp(passes("config_set", "{\"frequency\":531.25}"), "{\"frequency\":531.25}") == 0);
    CHECK(strcmp(passes("config_set", "{\"coreVoltage\":1250}"), "{\"coreVoltage\":1250}") == 0);
    static const char *const bad_values[] = {
        "{}", "[]", "null", "{\"frequency\":399}", "{\"frequency\":626}", "{\"frequency\":65535}", "{\"frequency\":-1}", "{\"frequency\":1e999}",
        "{\"frequency\":\"525\"}", "{\"coreVoltage\":999}", "{\"coreVoltage\":1251}", "{\"coreVoltage\":1150.5}", "{\"voltageTuningEnabled\":1}",
        "{\"frequency\":525,\"frequency\":9000}", "{\"frequency\":525,\"frequency\":500}", "{\"Frequency\":9000,\"frequency\":525}", "{\"frequency\":525,\"ssid\":\"x\"}",
        "{\"frequency\":525,\"fanspeed\":0}", "{\"overheat_mode\":0}"};
    for (size_t i = 0; i < sizeof(bad_values) / sizeof(bad_values[0]); i++) {
        if (strcmp(passes("config_set", bad_values[i]), "refused") != 0) printf("   %s\n", bad_values[i]);
        CHECK(strcmp(passes("config_set", bad_values[i]), "refused") == 0);
    }
    // A board without limits: nothing can be set.
    static const cloud_limits_t none;
    cloud_command_t c;
    const char *set = "{\"cmd\":\"/api/v1/config_set\",\"tick\":5,\"param\":{\"frequency\":0}}";
    CHECK(cloud_parse_command(set, strlen(set), &none, &c) && !c.param_ok);
    CHECK(cloud_parse_command(set, strlen(set), NULL, &c) && !c.param_ok);
}

/* A command with a signature of our own, for the tests that need many of them. */
static void sign(cloud_command_t *command, uint64_t tick);

static void test_doorkeeper(void)
{
    static cloud_guard_t guard;
    cloud_command_t c, d;
    memset(&guard, 0, sizeof(guard));
    CHECK(parse("{\"cmd\":\"/api/v1/power_off\",\"tick\":123456789012345,\"token\":\"" OFF_TOKEN "\"}", &c));
    CHECK(cloud_check_command(&guard, &c, ID, APP_KEY, NOW) == ERR_OK);
    CHECK(cloud_check_command(&guard, &c, ID, APP_KEY, NOW) == ERR_BUSY);                      // once is enough
    CHECK(cloud_check_command(&guard, &c, ID, APP_KEY, NOW + CLOUD_WINDOW_MS) == ERR_BUSY);     // the last moment
    CHECK(cloud_check_command(&guard, &c, ID, APP_KEY, NOW + CLOUD_WINDOW_MS + 1) == ERR_TIMEOUT); // too old
    memset(&guard, 0, sizeof(guard));
    CHECK(cloud_check_command(&guard, &c, ID, APP_KEY, NOW - 1) == ERR_TIMEOUT); // from the future
    CHECK(cloud_check_command(&guard, &c, ID, APP_KEY, 5) == ERR_TIMEOUT);       // after a restart, elsewhere
    CHECK(cloud_check_command(&guard, &c, ID, APP_KEY, NOW + (1ull << 32)) == ERR_TIMEOUT); // 32 bits later

    // The parameters are not signed, but the command is.
    CHECK(parse("{\"cmd\":\"/api/v1/power_mode\",\"tick\":123456789012400,\"token\":\"" MODE_TOKEN "\",\"param\":{\"power_mode\":\"low\"}}", &d));
    CHECK(cloud_check_command(&guard, &d, ID, APP_KEY, NOW + 100) == ERR_OK);
    // That is why new pools need more than the right signature: the owner has to allow them at home first. "Not
    // allowed" is only for the owner. Anybody else hears that the signature is wrong, whether it is allowed or not.
    static const char *const new_pools = "{\"cmd\":\"/api/v1/pools\",\"tick\":123456789012400,\"token\":\"" POOLS_TOKEN "\",\"param\":{\"pools\":[{},{}]}}";
    for (int allowed = 0; allowed < 2; allowed++) {
        cloud_limits_t limits = LIMITS;
        limits.pools = allowed;
        cloud_guard_t fresh = {0};
        CHECK(cloud_parse_command(new_pools, strlen(new_pools), &limits, &d) && d.kind == CLOUD_KIND_ORDER && d.param_ok && d.allowed == allowed);
        d.token[0] ^= 1;
        CHECK(cloud_check_command(&fresh, &d, ID, APP_KEY, NOW + 100) == ERR_SECRET_KEY_INVALID);
        d.token[0] ^= 1;
        CHECK(cloud_check_command(&fresh, &d, ID, APP_KEY, NOW + 100) == (allowed ? ERR_OK : ERR_UNSUPPORTED));
        CHECK(cloud_check_command(&fresh, &d, ID, APP_KEY, NOW + 100) == ERR_BUSY); // and nobody can keep it until it is allowed
        CHECK(cloud_check_command(&fresh, &d, ID, APP_KEY, NOW + 10 * 60000) == ERR_TIMEOUT);
    }
    CHECK(cloud_parse_command(new_pools, strlen(new_pools), NULL, &d) && !d.allowed); // nobody has said anything about it
    CHECK(parse("{\"cmd\":\"/api/v1/pools_get\",\"tick\":5}", &d) && d.allowed); // looking at them is another matter
    CHECK(parse("{\"cmd\":\"/api/v1/power_on\",\"tick\":123456789012345,\"token\":\"" OFF_TOKEN "\"}", &d));
    CHECK(cloud_check_command(&guard, &d, ID, APP_KEY, NOW) == ERR_SECRET_KEY_INVALID);
    d = c, d.tick++;
    CHECK(cloud_check_command(&guard, &d, ID, APP_KEY, NOW + 1) == ERR_SECRET_KEY_INVALID);
    d = c, d.token[63] ^= 1;
    CHECK(cloud_check_command(&guard, &d, ID, APP_KEY, NOW) == ERR_SECRET_KEY_INVALID);
    d = c, d.token[0] = 'D'; // capital letters are another text
    CHECK(cloud_check_command(&guard, &d, ID, APP_KEY, NOW) == ERR_SECRET_KEY_INVALID);
    d = c, d.token[0] = '\0';
    CHECK(cloud_check_command(&guard, &d, ID, APP_KEY, NOW) == ERR_SECRET_KEY_INVALID);
    d = c, d.token[63] = '\0'; // the beginning of the right one
    CHECK(cloud_check_command(&guard, &d, ID, APP_KEY, NOW) == ERR_SECRET_KEY_INVALID);
    CHECK(cloud_check_command(&guard, &c, "B" ID, APP_KEY, NOW) == ERR_SECRET_KEY_INVALID); // another miner

    // An empty key is a key that everybody has.
    d = c, strcpy(d.token, EMPTY_TOKEN);
    CHECK(cloud_check_command(&guard, &d, ID, "", NOW) == ERR_SECRET_KEY_INVALID);
    CHECK(cloud_check_command(&guard, &d, ID, NULL, NOW) == ERR_SECRET_KEY_INVALID);
    CHECK(cloud_check_command(&guard, &d, ID, "AAAA", NOW) == ERR_SECRET_KEY_INVALID);
    CHECK(cloud_check_command(&guard, &d, ID, "no base64!", NOW) == ERR_SECRET_KEY_INVALID);

    // Not on the list, and wrong parameters.
    memset(&guard, 0, sizeof(guard));
    CHECK(parse("{\"cmd\":\"/api/v1/upgrade\",\"tick\":1,\"param\":{\"url\":\"https://example.org/x.bin\"}}", &d));
    CHECK(cloud_check_command(&guard, &d, ID, APP_KEY, NOW) == ERR_UNSUPPORTED);
    CHECK(parse("{\"cmd\":\"/api/v1/power_mode\",\"tick\":123456789012400,\"token\":\"" MODE_TOKEN "\"}", &d));
    CHECK(cloud_check_command(&guard, &d, ID, APP_KEY, NOW + 100) == ERR_INVALID_PARAM);
    // Questions need no signature.
    CHECK(parse("{\"cmd\":\"/api/v1/tick_get\",\"tick\":123,\"token\":\"123\"}", &d));
    CHECK(cloud_check_command(&guard, &d, ID, APP_KEY, NOW) == ERR_OK);

    // A flood. Of 100 good orders in one minute 30 pass, and then the miner stops answering.
    memset(&guard, 0, sizeof(guard));
    int passed = 0, busy = 0, silent = 0;
    for (int i = 0; i < 100; i++) {
        sign(&c, NOW + (uint64_t)i);
        const int code = cloud_check_command(&guard, &c, ID, APP_KEY, NOW + 200);
        passed += code == ERR_OK, busy += code == ERR_BUSY, silent += code == CLOUD_IGNORE;
    }
    CHECK(passed == 30 && busy == 30 && silent == 40);
    CHECK(parse("{\"cmd\":\"/api/v1/heart\",\"tick\":1}", &d) && cloud_check_command(&guard, &d, ID, APP_KEY, NOW + 200) == ERR_OK);
    sign(&c, NOW + 60200);
    CHECK(cloud_check_command(&guard, &c, ID, APP_KEY, NOW + 60200) == ERR_OK); // the next minute

    // As many orders as possible for ten minutes, and every single one is tried again at once and
    // at the last moment. None may pass twice.
    memset(&guard, 0, sizeof(guard));
    static cloud_command_t old[330];
    passed = 0;
    int again = 0;
    for (int minute = 0; minute < 11; minute++) {
        for (int i = 0; i < 30; i++) {
            const uint64_t now = NOW + (uint64_t)minute * 60000 + (uint64_t)i;
            cloud_command_t *order = &old[minute * 30 + i];
            sign(order, now);
            passed += cloud_check_command(&guard, order, ID, APP_KEY, now) == ERR_OK;
            guard.questions = 0, guard.orders = guard.orders > 29 ? 29 : guard.orders; // only the list counts here
            for (int j = 0; j <= minute * 30 + i; j++) {
                guard.questions = 0;
                const int code = cloud_check_command(&guard, &old[j], ID, APP_KEY, now);
                again += code == ERR_OK;
                if (code == ERR_OK) printf("   order %d passes twice, at order %d\n", j, minute * 30 + i);
            }
        }
    }
    CHECK(passed == 330 && again == 0);
}

static void test_messages(void)
{
    const char *info = "{\"code\":0,\"duid\":\"x\",\"wan_ip\":\"0.0.0.0\",\"wireless_ip\":\"192.168.1.20\",\"model\":\"Bitaxe Gamma 601\",\"hw_version\":\"601a-1\","
                       "\"sdk_version\":\"v5.5.2\",\"app_version\":\"V1.0.1-rc.17\",\"timezone\":\"UTC+8\",\"work_mode\":\"normal\",\"power_mode\":\"low\","
                       "\"scheduleds\":[" SLOT("8") "],\"pools\":[{\"url\":\"p.example.org\",\"port\":3333,\"user\":\"bc1q\\\"x\",\"passwd\":\"hidden\",\"tls\":1,\"coin_type\":\"BTC\"}],"
                       "\"network\":{\"station_psk\":\"hidden\"}}";
    CHECK(same(cloud_make_hello(info, true, "02:00:00:00:00:01"),
               "{\"protocol\":1,\"pairing\":true,\"bluetooth\":\"02:00:00:00:00:01\",\"firmware\":\"V1.0.1-rc.17\",\"sdk\":\"v5.5.2\",\"model\":\"Bitaxe Gamma 601\","
               "\"hardware\":\"601a-1\",\"local_ip\":\"192.168.1.20\",\"timezone\":\"UTC+8\",\"work_mode\":\"normal\",\"power_mode\":\"low\","
               "\"pools\":[{\"url\":\"p.example.org\",\"port\":3333,\"user\":\"bc1q\\\"x\",\"tls\":1}],\"schedules\":[" SLOT("8") "]}"));
    CHECK(same(cloud_make_hello("{\"model\":\"caf\\u00e9<b>\"}", false, NULL),
               "{\"protocol\":1,\"pairing\":false,\"bluetooth\":\"\",\"firmware\":\"\",\"sdk\":\"\",\"model\":\"caf___b_\",\"hardware\":\"\",\"local_ip\":\"\","
               "\"timezone\":\"\",\"work_mode\":\"\",\"power_mode\":\"\",\"pools\":[],\"schedules\":[]}"));
    CHECK(!cloud_make_hello("[]", false, "") && !cloud_make_hello(NULL, false, "") && !cloud_make_hello("{", false, ""));
    CHECK(same(cloud_make_verify(info, true, 1, "WgCo_nU1"), "{\"protocol\":1,\"firmware\":\"V1.0.1-rc.17\",\"news\":true,\"terms\":1,\"previous\":\"WgCo_nU1\"}"));
    CHECK(same(cloud_make_verify(info, false, 12, NULL), "{\"protocol\":1,\"firmware\":\"V1.0.1-rc.17\",\"news\":false,\"terms\":12}"));
    CHECK(!cloud_make_verify(NULL, false, 1, NULL) && !cloud_make_verify("7", false, 1, NULL));

    // The number must stay a plain number, also with zeros at the end and in the biggest size.
    CHECK(same(cloud_make_status("{\"code\":0,\"tick\":77,\"wan_ip\":\"1.2.3.4\",\"pools\":[{\"passwd\":\"hidden\",\"user\":\"u\"}],\"x\":{\"station_PSK\":\"a\",\"token\":5}}", 100000000000000ull),
               "{\"code\":0,\"pools\":[{\"passwd\":\"*****\",\"user\":\"u\"}],\"x\":{\"station_PSK\":\"*****\",\"token\":0},\"tick\":100000000000000}"));
    CHECK(same(cloud_make_status("{}", CLOUD_TICK_MAX), "{\"tick\":999999999999999}"));
    CHECK(!cloud_make_status(NULL, 1) && !cloud_make_status("", 1) && !cloud_make_status("[]", 1));

    cloud_command_t c;
    CHECK(parse("{\"cmd\":\"/api/v1/power_off\",\"tick\":123456789012340,\"token\":\"" OFF_TOKEN "\"}", &c));
    CHECK(same(cloud_make_result(&c, ERR_OK, "{\"path\":\"/x\",\"tick\":4,\"code\":0,\"msg\":\"y\"}", 9), "{\"path\":\"/api/v1/power_off\",\"tick\":123456789012340,\"code\":0,\"msg\":\"OK\"}"));
    CHECK(same(cloud_make_result(&c, ERR_SECRET_KEY_INVALID, NULL, 9), "{\"path\":\"/api/v1/power_off\",\"tick\":123456789012340,\"code\":-406,\"msg\":\"error\"}"));
    // A handler that says no, and one that forgets to say yes.
    CHECK(same(cloud_make_result(&c, ERR_OK, "{\"code\":-2}", 9), "{\"path\":\"/api/v1/power_off\",\"tick\":123456789012340,\"code\":-2,\"msg\":\"Invalid parameter\"}"));
    CHECK(same(cloud_make_result(&c, ERR_OK, "{\"network\":{\"station_ssid\":\"home\",\"station_psk\":\"hidden\"}}", 9),
               "{\"network\":{\"station_ssid\":\"home\",\"station_psk\":\"*****\"},\"path\":\"/api/v1/power_off\",\"tick\":123456789012340,\"code\":0,\"msg\":\"OK\"}"));
    CHECK(parse("{\"cmd\":\"/api/v1/tick_get\",\"tick\":123,\"token\":\"123\"}", &c));
    CHECK(same(cloud_make_result(&c, ERR_OK, NULL, NOW), "{\"path\":\"/api/v1/tick_get\",\"tick\":123456789012345,\"code\":0,\"msg\":\"OK\"}"));
    CHECK(!cloud_make_result(&c, ERR_OK, "nonsense", NOW));
    // The app hears which of its commands it was that this firmware does not take.
    CHECK(parse("{\"cmd\":\"/api/v1/upgrade\",\"tick\":123456789012340,\"token\":\"" OFF_TOKEN "\"}", &c) && c.kind == CLOUD_KIND_UNKNOWN);
    CHECK(same(cloud_make_result(&c, ERR_UNSUPPORTED, NULL, NOW), "{\"path\":\"/api/v1/upgrade\",\"tick\":123456789012340,\"code\":-5,\"msg\":\"Unsupported operation\"}"));
}

/* Lets the memory run out at every single step. The answer may be "no", but never half a text. */
static void test_no_memory(void)
{
    const char *info = "{\"model\":\"m\",\"scheduleds\":[" SLOT("8") "],\"pools\":[{\"url\":\"u\",\"user\":\"v\",\"passwd\":\"hidden\"}]}";
    const char *heart = "{\"tick\":1,\"wan_ip\":\"x\",\"pools\":[{\"passwd\":\"abc\"},{\"passwd\":\"hidden\"}]}";
    const char *wish = "{\"cmd\":\"/api/v1/scheduled\",\"tick\":5,\"param\":{\"scheduleds\":[" SLOT("8") "," SLOT("9") "]}}";
    char *hello = cloud_make_hello(info, false, "b"), *status = cloud_make_status(heart, 7), *verify = cloud_make_verify(info, true, 1, "k");
    cloud_command_t full, c;
    CHECK(hello && status && parse(wish, &full) && full.param_ok);
    char *result = cloud_make_result(&full, 0, "{\"code\":0,\"pools\":[{\"passwd\":\"ab\"}]}", 7);
    int whole = 0, hidden = 0;
    for (long limit = 0; limit < 240; limit++) {
        char *texts[4];
        only_once = limit >= 120;
#define LIMIT (limit % 120)
        allocations_left = LIMIT;
        texts[0] = cloud_make_hello(info, false, "b");
        allocations_left = LIMIT;
        texts[1] = cloud_make_status(heart, 7);
        allocations_left = LIMIT;
        texts[2] = cloud_make_result(&full, 0, "{\"code\":0,\"pools\":[{\"passwd\":\"ab\"}]}", 7);
        allocations_left = LIMIT;
        texts[3] = cloud_make_verify(info, true, 1, "k");
        allocations_left = LIMIT;
        const bool ok = cloud_parse_command(wish, strlen(wish), &LIMITS, &c);
        allocations_left = -1;
        CHECK(!ok || !c.param_ok || memcmp(&c, &full, sizeof(c)) == 0);
        const char *const expected[] = {hello, status, result, verify};
        for (int i = 0; i < 4; i++) {
            if (!texts[i]) continue;
            if (strcmp(texts[i], expected[i]) == 0) whole++;
            else hidden++; // the mask did not fit any more, so there is an empty text instead
            CHECK(!strstr(texts[i], "\"abc\"") && !strstr(texts[i], "\"ab\"") && !strstr(texts[i], "hidden"));
            CHECK(strcmp(texts[i], expected[i]) == 0 || strstr(texts[i], "\"passwd\":\"\""));
            free(texts[i]);
        }
    }
    CHECK(whole > 0 && hidden > 0);
    free(hello), free(status), free(result), free(verify);
}

/* Millions of broken messages. Whatever passes must still keep to the rules. */
static void test_noise(long rounds, unsigned seed_number)
{
    static const char *const seeds[] = {
        "{\"cmd\":\"/api/v1/config_set\",\"tick\":5,\"param\":{\"frequency\":525,\"coreVoltage\":1150,\"voltageTuningEnabled\":true}}",
        "{\"cmd\":\"/api/v1/config_get\",\"tick\":5,\"param\":[\"frequency\",\"coreVoltage\"]}",
        "{\"cmd\":\"/api/v1/scheduled\",\"tick\":5,\"param\":{\"scheduleds\":[" SLOT("8") "," SLOT("9") "]}}",
        "{\"cmd\":\"/api/v1/power_mode\",\"tick\":5,\"param\":{\"power_mode\":\"low\"}}",
        "{\"online\":false,\"registered\":true,\"reason\":\"confirm\",\"link\":\"https://github.com/login/device\",\"code\":\"WDJB-MJHT\",\"seconds\":899,\"developer\":\"a-b\"}"};
    static const char spice[] = "\"\\{}[]:,0123456789-+.eEtfn/u \n<>";
    unsigned long long x = 88172645463325252ull + seed_number;
#define DICE(n) ((unsigned)((x ^= x << 13, x ^= x >> 7, x ^= x << 17) % (n)))
    long parsed = 0, passed = 0, settings_passed = 0;
    for (long round = 0; round < rounds; round++) {
        const char *seed = seeds[DICE(sizeof(seeds) / sizeof(seeds[0]))];
        size_t length = strlen(seed);
        char *text = malloc(length + 8);
        memcpy(text, seed, length);
        for (unsigned changes = 1 + DICE(4); changes && length > 1; changes--) {
            const size_t at = DICE(length), other = DICE(length);
            switch (DICE(5)) {
            case 0: text[at] = spice[DICE(sizeof(spice) - 1)]; break;
            case 1: text[at] = (char)DICE(256); break;
            case 2: memmove(text + at, text + at + 1, length - at - 1), length--; break;
            case 3: text[at] = text[other]; break;
            case 4: length = at + 1; break;
            }
        }
        char *exact = malloc(length);
        memcpy(exact, text, length);
        cloud_command_t c;
        cloud_state_t s;
        if (cloud_parse_command(exact, length, &LIMITS, &c)) {
            parsed++;
            if (c.param_ok && c.param[0]) {
                passed++;
                cJSON *param = cJSON_Parse(c.param);
                CHECK(param && strlen(c.param) < sizeof(c.param));
                if (strcmp(c.path, "/api/v1/config_set") == 0) {
                    settings_passed++;
                    const cJSON *f = cJSON_GetObjectItem(param, "frequency"), *v = cJSON_GetObjectItem(param, "coreVoltage");
                    CHECK(!f || (f->valuedouble >= 400 && f->valuedouble <= 625));
                    CHECK(!v || (v->valuedouble >= 1000 && v->valuedouble <= 1250));
                }
                cJSON_Delete(param);
            }
        }
        if (cloud_parse_state(exact, length, &s)) {
            CHECK(!s.link[0] || strcmp(s.link, "https://github.com/login/device") == 0 || strncmp(s.link, "https://ustarminer.", 19) == 0 ||
                  strncmp(s.link, "https://www.ustarminer.com/", 27) == 0);
        }
        free(exact), free(text);
    }
    printf("noise: %ld messages, %ld were commands, %ld had parameters that passed, %ld of them settings\n", rounds, parsed, passed, settings_passed);
    CHECK(parsed > rounds / 20 && passed > rounds / 500 && settings_passed >= rounds / 5000);
}

#include "mbedtls/base64.h"
#include "mbedtls/md.h"

static void sign(cloud_command_t *command, uint64_t tick)
{
    unsigned char key[64], mac[32];
    size_t length;
    char text[160];
    memset(command, 0, sizeof(*command));
    command->kind = CLOUD_KIND_ORDER, command->param_ok = command->allowed = true, command->tick = tick;
    strcpy(command->path, "/api/v1/led_stop");
    mbedtls_base64_decode(key, sizeof(key), &length, (const unsigned char *)APP_KEY, strlen(APP_KEY));
    snprintf(text, sizeof(text), "%s%s%llu", ID, command->path, (unsigned long long)tick);
    mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, length, (unsigned char *)text, strlen(text), mac);
    for (int i = 0; i < 32; i++) sprintf(command->token + 2 * i, "%02x", mac[i]);
}

#include <time.h>

/* Runs one test and says how long it took, when it took long. */
#define RUN(test)                                                                        \
    do {                                                                                 \
        const clock_t start = clock();                                                   \
        test;                                                                            \
        const double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;               \
        if (seconds > 1) printf("%s took %.1f s\n", #test, seconds);                      \
    } while (0)

/* test                     all tests, with a little noise
 * test noise ROUNDS SEED   only noise; several of these can run side by side */
int main(int argc, char **argv)
{
    cJSON_Hooks hooks = {.malloc_fn = scarce_malloc, .free_fn = free};
    cJSON_InitHooks(&hooks);
    if (argc == 4) {
        test_noise(atol(argv[2]), (unsigned)atol(argv[3]));
        return failures != 0;
    }
    RUN(test_key());
    RUN(test_topics());
    RUN(test_state());
    RUN(test_shape());
    RUN(test_parameters());
    RUN(test_doorkeeper());
    RUN(test_messages());
    RUN(test_no_memory());
    RUN(test_noise(20000, 0));
    printf("cloud_protocol: %d checks, %d wrong\n", checks, failures);
    return failures != 0;
}
