/*
 * test_cloud_plan.c - plays through what can happen between a miner and the cloud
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
 * There is no network here and no waiting: the clock is a number, and the cloud is a function.
 * First come the stories that should end well, then a few that should not, and in the end a very
 * confused cloud and a very nervous owner, for some years of the miner's life.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cloud_plan.h"

static int checks, failures;

#define CHECK(condition)                                              \
    do {                                                              \
        checks++;                                                     \
        if (!(condition)) {                                           \
            printf("line %d is wrong: %s\n", __LINE__, #condition);   \
            if (++failures == 20) exit(1); /* enough to start with */ \
        }                                                             \
    } while (0)

static unsigned long long x = 88172645463325252ull;

static uint32_t dice(void)
{
    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
    return (uint32_t)(x >> 16);
}

static cloud_state_t says(cloud_reason_t reason)
{
    cloud_state_t state = {.reason = reason};
    if (reason == CLOUD_REASON_WELCOME) strcpy(state.developer, "orbit-maker");
    if (reason == CLOUD_REASON_CONFIRM) {
        strcpy(state.code, "WDJB-MJHT");
        state.seconds = 900;
    }
    return state;
}

static cloud_state_t online(void)
{
    return (cloud_state_t){.online = true, .registered = true, .developer = "orbit-maker"};
}

/* Lets the time pass until something is due, or until `limit`. */
static unsigned pass(cloud_plan_t *plan, uint64_t *now, uint64_t limit)
{
    const uint64_t end = *now + limit;
    for (;;) {
        uint32_t wait;
        const unsigned todo = cloud_plan_tick(plan, true, *now, &wait);
        CHECK(wait > 0 || todo);
        if (todo || *now >= end) return todo;
        *now += wait ? wait : 1;
        if (*now > end) *now = end;
    }
}

#define YEAR (365ull * 24 * 3600 * 1000)

/* A miner that is online. */
static void bring_online(cloud_plan_t *plan, uint64_t *now)
{
    cloud_plan_start(plan, true, false, "orbit-maker", dice, *now);
    CHECK(pass(plan, now, 10000) == CLOUD_TODO_CONNECT);
    CHECK(cloud_plan_opened(plan, *now) == 0);
    cloud_state_t state = says(CLOUD_REASON_CONNECTING);
    CHECK(cloud_plan_heard(plan, &state, *now) == 0);
    state = online();
    CHECK(cloud_plan_heard(plan, &state, *now) == 0 && plan->open && plan->mode == CLOUD_WORKING);
}

static void test_off_is_off(void)
{
    cloud_plan_t plan;
    uint64_t now = 0;
    unsigned todo;
    cloud_plan_start(&plan, false, false, "", dice, now);
    CHECK(plan.mode == CLOUD_OFF && pass(&plan, &now, YEAR) == 0);
    // Switched on without a developer, or the other way round, is off as well.
    cloud_plan_start(&plan, true, false, "", dice, now);
    CHECK(plan.mode == CLOUD_OFF && pass(&plan, &now, YEAR) == 0);
    cloud_plan_start(&plan, false, false, "orbit-maker", dice, now);
    CHECK(plan.mode == CLOUD_OFF && pass(&plan, &now, YEAR) == 0);
    cloud_plan_start(&plan, false, false, NULL, dice, now);
    // The buttons that make no sense yet.
    CHECK(!cloud_plan_press(&plan, CLOUD_PRESS_CONNECT, now, &todo) && !todo);
    CHECK(!cloud_plan_press(&plan, CLOUD_PRESS_RELEASE, now, &todo) && !todo);
    CHECK(!cloud_plan_press(&plan, CLOUD_PRESS_CANCEL, now, &todo) && !todo);
    CHECK(!cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && todo == CLOUD_TODO_NOT_YET && plan.app_waits);
    CHECK(plan.mode == CLOUD_OFF && pass(&plan, &now, YEAR) == 0);
    // The owner has switched it off, and an app does not switch it on again. The page says what to press.
    cloud_plan_start(&plan, false, false, "orbit-maker", dice, now);
    CHECK(!cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && todo == CLOUD_TODO_NOT_YET && plan.app_waits);
    CHECK(!plan.on && plan.mode == CLOUD_OFF && pass(&plan, &now, YEAR) == 0);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_CONNECT, now, &todo) && plan.on && !plan.app_waits);
    // Half of what was stored is gone: the cloud is on, and nobody is the owner. That is not enough, either.
    cloud_plan_start(&plan, true, false, "", dice, now);
    CHECK(!cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && plan.app_waits && plan.mode == CLOUD_OFF);
}

static void test_verification(void)
{
    cloud_plan_t plan;
    uint64_t now = 5000;
    unsigned todo;
    cloud_plan_start(&plan, false, false, "", dice, now);
    cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_VERIFY, now, &todo) && todo == 0 && plan.mode == CLOUD_VERIFYING);
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT); // at once
    cloud_plan_opened(&plan, now);
    cloud_state_t state = says(CLOUD_REASON_CONFIRM);
    CHECK(cloud_plan_heard(&plan, &state, now) == 0 && cloud_plan_code_seconds(&plan, now) == 900);
    CHECK(cloud_plan_code_seconds(&plan, now + 60000) == 840 && cloud_plan_code_seconds(&plan, now + 900000) == 0);

    // The Wi-Fi stumbles. The miner comes back and hears the same code again.
    now += 60000;
    CHECK(cloud_plan_lost(&plan, now) == CLOUD_TODO_CLOSE && plan.mode == CLOUD_VERIFYING);
    CHECK(cloud_plan_code_seconds(&plan, now) == 0);
    CHECK(pass(&plan, &now, 5000) == CLOUD_TODO_CONNECT);
    cloud_plan_opened(&plan, now);
    cloud_plan_heard(&plan, &state, now);

    state = says(CLOUD_REASON_WELCOME);
    now += 30000;
    CHECK(cloud_plan_heard(&plan, &state, now) == (CLOUD_TODO_CLOSE | CLOUD_TODO_KEEP_KEY | CLOUD_TODO_SAVE | CLOUD_TODO_LOCK_OUT));
    CHECK(plan.mode == CLOUD_WORKING && plan.on && !plan.app_waits && strcmp(plan.developer, "orbit-maker") == 0);
    CHECK(plan.result == CLOUD_REASON_WELCOME && pass(&plan, &now, 0) == CLOUD_TODO_CONNECT); // and now to work
    cloud_plan_opened(&plan, now);
    state = online();
    CHECK(cloud_plan_heard(&plan, &state, now) == 0 && plan.result == CLOUD_REASON_NONE);

    // Every way to say no leaves the miner as it was before.
    static const cloud_reason_t noes[] = {CLOUD_REASON_DECLINED, CLOUD_REASON_EXPIRED, CLOUD_REASON_NO_EMAIL, CLOUD_REASON_TAKEN,
                                          CLOUD_REASON_LIMIT, CLOUD_REASON_BLOCKED, CLOUD_REASON_TRY_LATER, CLOUD_REASON_OTHER,
                                          CLOUD_REASON_RELEASED, CLOUD_REASON_ELSEWHERE};
    for (size_t i = 0; i < sizeof(noes) / sizeof(noes[0]); i++) {
        for (int before = 0; before < 2; before++) {
            cloud_plan_start(&plan, before, false, before ? "orbit-maker" : "", dice, now);
            CHECK(cloud_plan_press(&plan, CLOUD_PRESS_VERIFY, now, &todo));
            CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
            cloud_plan_opened(&plan, now);
            state = says(noes[i]);
            CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_CLOSE);
            CHECK(plan.result == noes[i] && plan.on == before && !plan.open);
            CHECK(plan.mode == (before ? CLOUD_WORKING : CLOUD_OFF) && (plan.developer[0] != 0) == before);
            if (!before) CHECK(pass(&plan, &now, YEAR) == 0);
            if (!before) continue;
            // It goes on with the old key, and the page still tells how the verification ended.
            CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
            state = online();
            cloud_plan_heard(&plan, &state, now);
            const bool stays = i < 5;
            CHECK(plan.result == (stays ? noes[i] : CLOUD_REASON_NONE));
        }
    }

    // Nobody enters the code, and the cloud forgets to say so.
    cloud_plan_start(&plan, false, false, "", dice, now);
    cloud_plan_press(&plan, CLOUD_PRESS_VERIFY, now, &todo);
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
    state = says(CLOUD_REASON_CONFIRM);
    cloud_plan_heard(&plan, &state, now);
    const uint64_t start = now;
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CLOSE && now - start <= 20 * 60000);
    CHECK(plan.mode == CLOUD_OFF && plan.result == CLOUD_REASON_EXPIRED);

    // The owner changes the mind.
    cloud_plan_press(&plan, CLOUD_PRESS_VERIFY, now, &todo);
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_CANCEL, now, &todo) && todo == CLOUD_TODO_CLOSE && plan.mode == CLOUD_OFF);
    CHECK(cloud_plan_heard(&plan, &state, now) == 0 && !plan.open); // a late message changes nothing
    CHECK(cloud_plan_lost(&plan, now) == 0 && cloud_plan_refused(&plan, 5, now) == 0 && cloud_plan_opened(&plan, now) == 0);
    CHECK(pass(&plan, &now, YEAR) == 0);
}

static void test_work(void)
{
    cloud_plan_t plan;
    uint64_t now = 1000;
    unsigned todo;
    cloud_state_t state;

    bring_online(&plan, &now);
    CHECK(pass(&plan, &now, YEAR) == 0); // stays online for a year without a word

    // The cloud gets a new version, and a thousand miners lose it at once. They come back one by one.
    int early = 0, late = 0;
    for (int i = 0; i < 1000; i++) {
        uint64_t then = now;
        cloud_plan_t one = plan;
        cloud_plan_lost(&one, then);
        CHECK(pass(&one, &then, YEAR) == CLOUD_TODO_CONNECT && then - now >= 5000 && then - now <= 60000);
        early += then - now < 32500, late += then - now >= 32500;
    }
    CHECK(early > 400 && late > 400);

    // The cloud is away for a day. The miner knocks quickly at first, and then every few minutes.
    int knocks = 0;
    const uint64_t start = now;
    uint64_t last = now, longest = 0;
    CHECK(cloud_plan_lost(&plan, now) == CLOUD_TODO_CLOSE);
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT && now - last >= 5000 && now - last <= 60000);
    while (now - start < 24ull * 3600 * 1000) {
        knocks++;
        cloud_plan_lost(&plan, now);
        last = now;
        CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT);
        if (now - last > longest) longest = now - last;
    }
    CHECK(longest <= 5 * 60000 && knocks > 288 && knocks < 600);
    cloud_plan_opened(&plan, now);

    // It opens the door and then says nothing.
    last = now;
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CLOSE && now - last == 30000);
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT);
    last = now;
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CLOSE && now - last == 60000); // not even the door

    // The Wi-Fi is away for a day. Nobody knocks, and nobody waits for long afterwards.
    uint32_t wait;
    for (int i = 0; i < 24 * 3600; i++, now += 1000) CHECK(cloud_plan_tick(&plan, false, now, &wait) == 0 && wait <= 1000);
    CHECK(pass(&plan, &now, 10000) == CLOUD_TODO_CONNECT);

    // "Not now": a minute at least.
    last = now;
    CHECK(cloud_plan_refused(&plan, 3, now) == CLOUD_TODO_CLOSE && plan.result == CLOUD_REASON_TRY_LATER);
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT && now - last >= 60000 && now - last <= 120000);
    last = now;
    state = says(CLOUD_REASON_TRY_LATER);
    CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_CLOSE);
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT && now - last >= 60000);

    // Its "not now" is still good when the Wi-Fi has been away for a moment.
    cloud_plan_heard(&plan, &state, now);
    last = now;
    for (int i = 0; i < 5; i++, now += 1000) CHECK(cloud_plan_tick(&plan, false, now, &wait) == 0);
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT && now - last >= 60000);

    // "Never": some hours, and not the same for everybody. And the button does not wait for that.
    last = now;
    CHECK(cloud_plan_refused(&plan, 5, now) == CLOUD_TODO_CLOSE && plan.result == CLOUD_REASON_REFUSED && plan.on);
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT && now - last >= 3ull * 3600 * 1000 && now - last <= 6ull * 3600 * 1000);
    cloud_plan_refused(&plan, 5, now);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_CONNECT, now, &todo) && todo == CLOUD_TODO_SAVE);
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_CONNECT, now, &todo) && todo == 0 && plan.open); // already on its way

    // Somebody else has our key. Two miners must not push each other out all day.
    bring_online(&plan, &now);
    last = now;
    state = says(CLOUD_REASON_ELSEWHERE);
    CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_CLOSE && plan.result == CLOUD_REASON_ELSEWHERE);
    for (int i = 0; i < 5; i++, now += 1000) CHECK(cloud_plan_tick(&plan, false, now, &wait) == 0); // Wi-Fi away for a moment
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT && now - last >= 30 * 60000 && now - last <= 60 * 60000);

    // "I do not know your key." That can be true, or a mistake at the other end. The miner says so and asks again
    // later: one mistake there must not switch off every miner for good.
    bring_online(&plan, &now);
    last = now;
    state = says(CLOUD_REASON_VERIFY);
    CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_CLOSE && plan.on && plan.developer[0]);
    CHECK(plan.mode == CLOUD_WORKING && plan.result == CLOUD_REASON_VERIFY);
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT && now - last >= 3ull * 3600 * 1000);
    state = online();
    CHECK(cloud_plan_heard(&plan, &state, now) == 0 && plan.result == CLOUD_REASON_NONE);
    // But a miner that has lost its key has nothing to ask for.
    cloud_plan_lost(&plan, now);
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT);
    CHECK(cloud_plan_no_key(&plan, now) == (CLOUD_TODO_CLOSE | CLOUD_TODO_SAVE));
    CHECK(plan.mode == CLOUD_OFF && !plan.on && !plan.developer[0] && plan.result == CLOUD_REASON_VERIFY);
    CHECK(cloud_plan_no_key(&plan, now) == 0 && pass(&plan, &now, YEAR) == 0);

    // A word that this firmware does not know yet does not send a miner away.
    bring_online(&plan, &now);
    state = says(CLOUD_REASON_OTHER);
    CHECK(cloud_plan_heard(&plan, &state, now) == 0 && plan.open && plan.on && plan.mode == CLOUD_WORKING);

    // Off and on again.
    bring_online(&plan, &now);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_DISCONNECT, now, &todo) && todo == (CLOUD_TODO_CLOSE | CLOUD_TODO_SAVE));
    CHECK(plan.mode == CLOUD_OFF && !plan.on && plan.developer[0] && pass(&plan, &now, YEAR) == 0);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_CONNECT, now, &todo) && todo == CLOUD_TODO_SAVE && plan.on);
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);

    // The app adds the miner: a new hello, even when the connection is fine.
    bring_online(&plan, &now);
    CHECK(cloud_plan_in_app(&plan, true, now) == 0); // nobody has asked for this miner, so the cloud cannot close Bluetooth
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && todo == CLOUD_TODO_CLOSE && !plan.app_waits);
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT && plan.mode == CLOUD_WORKING && plan.pairing_until);
    // The connection breaks before the cloud is ready. The next hello has to say it again.
    cloud_plan_opened(&plan, now);
    CHECK(cloud_plan_lost(&plan, now) == CLOUD_TODO_CLOSE && plan.pairing_until);
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT && plan.pairing_until);
    state = says(CLOUD_REASON_CONNECTING);
    CHECK(cloud_plan_heard(&plan, &state, now) == 0 && plan.pairing_until);
    state = online();
    CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_READY && plan.app_called);
    CHECK(cloud_plan_heard(&plan, &state, now) == 0); // once is enough: saying it again would throw the app out
    // The app finishes, and the cloud passes it on.
    CHECK(cloud_plan_in_app(&plan, true, now) == CLOUD_TODO_ADDED && !plan.pairing_until && !plan.app_called);
    CHECK(pass(&plan, &now, YEAR) == 0);
    // The owner removes the miner in the app. Then it is in the list of new miners again.
    CHECK(cloud_plan_in_app(&plan, false, now) == CLOUD_TODO_NOT_YET && plan.mode == CLOUD_WORKING && plan.open);
    CHECK(cloud_plan_in_app(&plan, true, now) == 0); // a year later, and out of nowhere
    CHECK(pass(&plan, &now, YEAR) == 0);
}

/* The app adds the miner, and something goes wrong. In the end the miner must be free for the next try. */
static void test_pairing_goes_wrong(void)
{
    cloud_plan_t plan;
    uint64_t now = 1000;
    unsigned todo;
    cloud_state_t state = online();
    uint64_t start;

    // The cloud is away for longer than the app waits. The next day is an ordinary day.
    bring_online(&plan, &now);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && plan.pairing_until);
    unsigned all = 0;
    start = now;
    while (now - start < 5 * 60000) {
        all |= pass(&plan, &now, 1000);
        if (plan.pairing_until) CHECK(now - start < 3 * 60000 && !(all & CLOUD_TODO_NOT_YET));
        if (plan.open) cloud_plan_lost(&plan, now);
    }
    CHECK(all & CLOUD_TODO_NOT_YET && !plan.pairing_until);
    while (!(pass(&plan, &now, YEAR) & CLOUD_TODO_CONNECT)) continue;
    CHECK(cloud_plan_heard(&plan, &state, now) == 0);

    // The cloud is ready, but the phone has gone to sleep.
    for (int again = 0; again < 2; again++) {
        CHECK(cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && todo == CLOUD_TODO_CLOSE);
        CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
        CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_READY);
        start = now;
        CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_NOT_YET && now - start == 60000 && plan.open);
        CHECK(pass(&plan, &now, 10 * 60000) == 0);
    }
    CHECK(cloud_plan_in_app(&plan, true, now) == CLOUD_TODO_ADDED); // it was only slow

    // The connection breaks at the last moment, and nobody knows whether the app has finished. Then
    // leave it alone: a miner that is in an app must not offer itself to the next one.
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
    CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_READY);
    CHECK(cloud_plan_lost(&plan, now) == (CLOUD_TODO_CLOSE | CLOUD_TODO_ADDED) && !plan.pairing_until && !plan.app_called);
    CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT && cloud_plan_heard(&plan, &state, now) == 0);
    CHECK(pass(&plan, &now, YEAR) == 0);

    // The phone starts all over while the miner waits for it to finish. That is a new try, and not the end of the old one.
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
    CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_READY);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && todo == CLOUD_TODO_CLOSE && !plan.app_called);
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT && cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_READY);
    CHECK(cloud_plan_in_app(&plan, true, now) == CLOUD_TODO_ADDED);

    // Removed and added again at once: "removed" comes late and means the time before.
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
    CHECK(cloud_plan_in_app(&plan, false, now) == 0 && plan.pairing_until);
    CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_READY && cloud_plan_in_app(&plan, false, now) == 0 && plan.app_called);

    // Whoever switches the cloud off does not want the app to go on either.
    bring_online(&plan, &now);
    cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_DISCONNECT, now, &todo) && todo == (CLOUD_TODO_NOT_YET | CLOUD_TODO_SAVE) && !plan.pairing_until);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_CONNECT, now, &todo) && todo == CLOUD_TODO_SAVE && !plan.pairing_until);
    // While the owner is busy at GitHub, the app has to wait.
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_VERIFY, now, &todo));
    CHECK(!cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && todo == CLOUD_TODO_NOT_YET && plan.mode == CLOUD_VERIFYING);
}

static void test_release(void)
{
    cloud_plan_t plan;
    uint64_t now = 1000;
    unsigned todo;
    bring_online(&plan, &now);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_RELEASE, now, &todo) && todo == (CLOUD_TODO_CLOSE | CLOUD_TODO_SAVE) && plan.mode == CLOUD_RELEASING);
    CHECK(!cloud_plan_press(&plan, CLOUD_PRESS_PAIR, now, &todo) && !cloud_plan_press(&plan, CLOUD_PRESS_CONNECT, now, &todo));
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
    cloud_plan_opened(&plan, now);
    cloud_state_t state = says(CLOUD_REASON_RELEASED);
    CHECK(cloud_plan_heard(&plan, &state, now) == (CLOUD_TODO_CLOSE | CLOUD_TODO_FORGET | CLOUD_TODO_SAVE));
    CHECK(plan.mode == CLOUD_OFF && !plan.on && !plan.developer[0] && plan.result == CLOUD_REASON_RELEASED);
    CHECK(pass(&plan, &now, YEAR) == 0);

    // "I do not know you" is just as good: there is no place any more.
    bring_online(&plan, &now);
    cloud_plan_press(&plan, CLOUD_PRESS_RELEASE, now, &todo);
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
    state = says(CLOUD_REASON_VERIFY);
    CHECK(cloud_plan_heard(&plan, &state, now) == (CLOUD_TODO_CLOSE | CLOUD_TODO_FORGET | CLOUD_TODO_SAVE));
    CHECK(plan.mode == CLOUD_OFF && !plan.on && !plan.developer[0] && plan.result == CLOUD_REASON_RELEASED);

    // The cloud cannot be reached, or it says no. Whoever gives a miner away wants it to be silent all the same.
    // It still has its place, so the button works again later.
    for (int i = 0; i < 3; i++) {
        bring_online(&plan, &now);
        cloud_plan_press(&plan, CLOUD_PRESS_RELEASE, now, &todo);
        const uint64_t start = now;
        unsigned all = 0;
        while (plan.mode == CLOUD_RELEASING && now - start < YEAR) {
            all |= pass(&plan, &now, YEAR);
            if (!plan.open) continue;
            state = says(i == 1 ? CLOUD_REASON_BLOCKED : CLOUD_REASON_TRY_LATER);
            all |= i ? cloud_plan_heard(&plan, &state, now) : cloud_plan_lost(&plan, now);
        }
        CHECK(plan.mode == CLOUD_OFF && !plan.on && plan.developer[0] && all & CLOUD_TODO_SAVE && now - start <= 2 * 60000);
        CHECK(plan.result == (i == 1 ? CLOUD_REASON_BLOCKED : CLOUD_REASON_UNREACHABLE));
        CHECK(pass(&plan, &now, YEAR) == 0);
        CHECK(cloud_plan_press(&plan, CLOUD_PRESS_RELEASE, now, &todo) && plan.mode == CLOUD_RELEASING);
        // The owner keeps it after all. The cloud was off, and it stays off.
        CHECK(cloud_plan_press(&plan, CLOUD_PRESS_CANCEL, now, &todo) && plan.mode == CLOUD_OFF && plan.developer[0]);
    }
    state = says(CLOUD_REASON_RELEASED);
    // Nobody can talk the miner into forgetting its key.
    bring_online(&plan, &now);
    CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_CLOSE && plan.on && plan.developer[0]);
    bring_online(&plan, &now);
    state = says(CLOUD_REASON_WELCOME);
    CHECK(cloud_plan_heard(&plan, &state, now) == CLOUD_TODO_CLOSE && plan.on);
}

/* Whoever sells a miner presses the button and pulls the plug. The cloud may not have answered yet, and the
 * next owner must not start a miner that is still connected. */
static void test_the_plug_is_pulled(void)
{
    cloud_plan_t plan;
    uint64_t now = 1000;
    unsigned todo;
    bool on, pools;
    bring_online(&plan, &now);
    cloud_plan_press(&plan, CLOUD_PRESS_ALLOW_POOLS, now, &todo);
    cloud_plan_stored(&plan, &on, &pools);
    CHECK(on && pools);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_RELEASE, now, &todo) && todo & CLOUD_TODO_SAVE);
    cloud_plan_stored(&plan, &on, &pools);
    CHECK(!on && !pools);
    // "Cancel": everything is as it was, also after the next start.
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_CANCEL, now, &todo) && todo & CLOUD_TODO_SAVE && plan.mode == CLOUD_WORKING);
    cloud_plan_stored(&plan, &on, &pools);
    CHECK(on && pools);
    // What the next start makes of it.
    cloud_plan_press(&plan, CLOUD_PRESS_RELEASE, now, &todo);
    cloud_plan_stored(&plan, &on, &pools);
    cloud_plan_start(&plan, on, pools, "orbit-maker", dice, now);
    CHECK(plan.mode == CLOUD_OFF && !plan.pools && pass(&plan, &now, YEAR) == 0);
}

/* "The app may change my pools": a word of the owner, and it goes when the owner goes. */
static void test_pools(void)
{
    cloud_plan_t plan;
    uint64_t now = 1000;
    unsigned todo;
    // Every miner starts without it, and it has nothing to do with the connection.
    bring_online(&plan, &now);
    CHECK(!plan.pools);
    plan.pools_asked = true; // the app has tried
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_ALLOW_POOLS, now, &todo) && todo == CLOUD_TODO_SAVE);
    CHECK(plan.pools && !plan.pools_asked && plan.open && plan.mode == CLOUD_WORKING);
    // While the owner stays, it stays: when the cloud is off, and with a new key.
    cloud_plan_press(&plan, CLOUD_PRESS_DISCONNECT, now, &todo);
    cloud_plan_press(&plan, CLOUD_PRESS_VERIFY, now, &todo);
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
    plan.pools_asked = true;
    cloud_state_t state = says(CLOUD_REASON_WELCOME);
    CHECK(cloud_plan_heard(&plan, &state, now) & CLOUD_TODO_SAVE && plan.pools && !plan.pools_asked);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_LOCK_POOLS, now, &todo) && todo == CLOUD_TODO_SAVE && !plan.pools);
    // Passed on without a reset, and somebody else verifies it: the new owner has not allowed anything yet.
    cloud_plan_press(&plan, CLOUD_PRESS_ALLOW_POOLS, now, &todo);
    cloud_plan_press(&plan, CLOUD_PRESS_VERIFY, now, &todo);
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT && plan.pools);
    strcpy(state.developer, "the-next-one");
    CHECK(cloud_plan_heard(&plan, &state, now) & CLOUD_TODO_SAVE && !plan.pools && strcmp(plan.developer, "the-next-one") == 0);
    // The page asks for it before the miner is verified, too.
    cloud_plan_start(&plan, false, false, "", dice, now);
    CHECK(cloud_plan_press(&plan, CLOUD_PRESS_ALLOW_POOLS, now, &todo) && plan.pools && plan.mode == CLOUD_OFF && !plan.on);

    // Given up, unknown to the cloud, not given up because the cloud said no, and a miner that has lost its key.
    for (int i = 0; i < 4; i++) {
        bring_online(&plan, &now);
        cloud_plan_press(&plan, CLOUD_PRESS_ALLOW_POOLS, now, &todo);
        plan.pools_asked = true;
        if (i == 3) {
            cloud_plan_lost(&plan, now);
            CHECK(pass(&plan, &now, YEAR) == CLOUD_TODO_CONNECT);
            todo = cloud_plan_no_key(&plan, now);
        } else {
            cloud_plan_press(&plan, CLOUD_PRESS_RELEASE, now, &todo);
            CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT && plan.pools); // there is still a button "Cancel"
            state = says(i == 0 ? CLOUD_REASON_RELEASED : i == 1 ? CLOUD_REASON_VERIFY : CLOUD_REASON_BLOCKED);
            todo = cloud_plan_heard(&plan, &state, now);
        }
        CHECK(todo & CLOUD_TODO_SAVE && !plan.on && !plan.pools && !plan.pools_asked);
    }
    // Also when the cloud was off all the time, and only this was on.
    cloud_plan_start(&plan, false, true, "orbit-maker", dice, now);
    CHECK(plan.pools && cloud_plan_press(&plan, CLOUD_PRESS_RELEASE, now, &todo));
    CHECK(pass(&plan, &now, 0) == CLOUD_TODO_CONNECT);
    CHECK(cloud_plan_heard(&plan, &state, now) & CLOUD_TODO_SAVE && !plan.pools && plan.developer[0]);
}

/* Everything at random. Whatever happens, some things must stay true. */
static void test_life(long steps)
{
    cloud_plan_t plan;
    uint64_t now = 0, quiet_since = 0;
    long connects = 0, quiet_connects = 0, welcomes = 0, releases = 0, pairings = 0;
    cloud_plan_start(&plan, false, false, "", dice, now);
    for (long step = 0; step < steps; step++) {
        const cloud_plan_t before = plan;
        unsigned todo = 0;
        uint32_t wait = 0;
        const unsigned what = dice() % 100;
        bool allowed = false;
        if (what < 3) {
            const cloud_press_t button = (cloud_press_t)(dice() % (CLOUD_PRESS_PAIR + 1));
            cloud_plan_press(&plan, button, now, &todo);
            allowed = button == CLOUD_PRESS_ALLOW_POOLS;
            quiet_since = now, quiet_connects = 0;
        } else if (what < 10) {
            todo = cloud_plan_opened(&plan, now);
        } else if (what < 14) {
            todo = cloud_plan_refused(&plan, (int)(dice() % 7), now);
        } else if (what < 20) {
            todo = cloud_plan_lost(&plan, now);
        } else if (what < 45) {
            const bool good = dice() % 2;
            const cloud_state_t state = good ? online() : says((cloud_reason_t)(dice() % (CLOUD_REASON_OTHER + 1)));
            todo = cloud_plan_heard(&plan, &state, now);
            CHECK(!(todo & CLOUD_TODO_KEEP_KEY) || (before.mode == CLOUD_VERIFYING && state.reason == CLOUD_REASON_WELCOME));
            CHECK(!(todo & CLOUD_TODO_FORGET) || (before.mode == CLOUD_RELEASING &&
                                                  (state.reason == CLOUD_REASON_RELEASED || state.reason == CLOUD_REASON_VERIFY)));
            // Nothing that the cloud says switches a miner off, unless the owner is giving it away.
            CHECK((plan.on || !before.on) && (plan.pools || !before.pools) ? true : before.mode == CLOUD_RELEASING);
            CHECK(!(todo & CLOUD_TODO_READY) || (good && before.pairing_until && !before.app_called));
            welcomes += (todo & CLOUD_TODO_KEEP_KEY) != 0, releases += (todo & CLOUD_TODO_FORGET) != 0;
            pairings += (todo & CLOUD_TODO_READY) != 0;
        } else if (what < 47 && plan.state.online) {
            todo = cloud_plan_in_app(&plan, dice() % 2, now);
        } else {
            const bool network = dice() % 20;
            todo = cloud_plan_tick(&plan, network, now, &wait);
            if (todo & CLOUD_TODO_CONNECT) {
                CHECK(network && plan.open && plan.mode != CLOUD_OFF && (!before.open || todo & CLOUD_TODO_CLOSE));
                connects++, quiet_connects++;
                if (now - quiet_since > 3600 * 1000) { // an hour without a button
                    CHECK((uint64_t)quiet_connects < 20 + (now - quiet_since) / 1000);
                }
            }
        }
        // The app never hears two different things at once, and when a pairing ends, it hears something.
        const unsigned news = todo & (CLOUD_TODO_NOT_YET | CLOUD_TODO_READY | CLOUD_TODO_ADDED);
        CHECK((news & (news - 1)) == 0);
        CHECK(!before.pairing_until || plan.pairing_until || news);
        CHECK(!plan.pairing_until || (plan.mode == CLOUD_WORKING && plan.pairing_until <= now + 3 * 60000));
        CHECK(!plan.app_called || (plan.open && plan.pairing_until));
        // Whoever closes a connection has to say so, and nobody opens one behind our back.
        CHECK(!(before.open && !plan.open) || todo & CLOUD_TODO_CLOSE);
        CHECK(!(!before.open && plan.open) || todo & CLOUD_TODO_CONNECT);
        // What is stored must always be told, or the miner forgets it at the next start.
        bool on[2], pools[2];
        cloud_plan_stored(&before, &on[0], &pools[0]);
        cloud_plan_stored(&plan, &on[1], &pools[1]);
        CHECK((on[0] == on[1] && pools[0] == pools[1] && strcmp(before.developer, plan.developer) == 0) || todo & CLOUD_TODO_SAVE);
        // Only the owner can let the app change the pools, with the button at home.
        CHECK(!plan.pools || before.pools || allowed);
        CHECK(plan.mode != CLOUD_WORKING || (plan.on && plan.developer[0]));
        CHECK(plan.mode != CLOUD_OFF || (!plan.open && !(plan.on && plan.developer[0])));
        CHECK((plan.give_up_at != 0) == (plan.mode == CLOUD_VERIFYING || plan.mode == CLOUD_RELEASING));
        now += dice() % 3 ? dice() % 100 : wait;
    }
    printf("life: %ld steps, %.0f days, %ld connections, %ld times verified, %ld times paired, %ld times given up\n", steps,
           (double)now / 86400000.0, connects, welcomes, pairings, releases);
    CHECK(connects > steps / 100 && welcomes > 20 && releases > 5 && pairings > 20);
}

int main(int argc, char **argv)
{
    test_off_is_off();
    test_verification();
    test_work();
    test_pairing_goes_wrong();
    test_release();
    test_the_plug_is_pulled();
    test_pools();
    test_life(argc > 1 ? atol(argv[1]) : 2000000);
    printf("cloud_plan: %d checks, %d wrong\n", checks, failures);
    return failures != 0;
}
