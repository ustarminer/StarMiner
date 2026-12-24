/*
 * cloud_plan.c - when the miner connects to the StarMiner Cloud, and what it says first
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
 * The idea is in cloud_plan.h.
 */

#include "cloud_plan.h"

#include <string.h>

#define SECONDS 1000u
#define MINUTES (60u * SECONDS)
#define HOURS (60u * MINUTES)

#define FIRST_PAUSE (5u * SECONDS)    // after the first failure; then 10, 20, 40 ...
#define CROWD (60u * SECONDS)         // when all miners have lost the cloud at once, they come back in this time
#define LONGEST_PAUSE (5u * MINUTES)  // ... up to this
#define GOOD_AFTER (1u * MINUTES)     // a connection that lived this long wipes the slate clean
#define DOOR_TIME (60u * SECONDS)     // for finding the cloud, and for the encryption to start
#define SILENCE (30u * SECONDS)       // and then the cloud has to say something in this time
#define VERIFY_TIME (20u * MINUTES)   // a code of GitHub is good for 15 minutes
#define RELEASE_TIME (2u * MINUTES)
#define PAIRING_TIME (3u * MINUTES)     // the app waits for two until the cloud is ready
#define ADDING_TIME (1u * MINUTES)      // the rest happens in the app, and takes a few seconds
#define LATE_NEWS (15u * MINUTES)       // "an app has added you" can come late, but not out of nowhere
#define PAUSE_ELSEWHERE (30u * MINUTES) // another miner uses our key: do not fight over the place
#define PAUSE_REFUSED (6u * HOURS)      // blocked, or not one of ours: waiting will hardly help (3 to 6 hours)
#define IDLE (60u * SECONDS)

static bool is_verified(const cloud_plan_t *plan)
{
    return plan->developer[0] != '\0';
}

/* The mode when nothing special is going on. */
static cloud_mode_t resting(const cloud_plan_t *plan)
{
    return plan->on && is_verified(plan) ? CLOUD_WORKING : CLOUD_OFF;
}

static unsigned close_connection(cloud_plan_t *plan)
{
    unsigned todo = plan->open ? CLOUD_TODO_CLOSE : 0;
    plan->open = plan->inside = plan->heard = false;
    plan->good_since = 0;
    memset(&plan->state, 0, sizeof(plan->state));
    if (plan->app_called) {
        // The app was about to finish, and the news that it has may have got lost with this
        // connection. So believe that it has.
        plan->app_called = false;
        plan->pairing_until = 0;
        todo |= CLOUD_TODO_ADDED;
    }
    return todo;
}

/* The app did not get there. Without this, the miner would call itself "in the app" for ever, and
 * the app would not show it in the list of new miners any more. */
static unsigned stop_pairing(cloud_plan_t *plan)
{
    const bool was_pairing = plan->pairing_until;
    plan->app_called = false;
    plan->pairing_until = 0;
    return was_pairing ? CLOUD_TODO_NOT_YET : 0;
}

/* Somewhere between half the time and all of it. */
static void try_again_in(cloud_plan_t *plan, uint32_t pause, uint64_t now)
{
    plan->next_try = now + pause / 2 + plan->dice() % (pause / 2 + 1);
}

/* Every failure doubles the pause. */
static void back_off(cloud_plan_t *plan, uint32_t shortest, uint64_t now)
{
    uint32_t pause = plan->pause ? plan->pause * 2 : FIRST_PAUSE;
    if (pause < shortest) pause = shortest;
    if (pause > LONGEST_PAUSE) pause = LONGEST_PAUSE;
    plan->pause = pause;
    // "In a minute at the earliest" really means that, so the dice only make it longer.
    try_again_in(plan, shortest ? pause * 2 : pause, now);
}

static unsigned go(cloud_plan_t *plan, cloud_mode_t mode, uint64_t now)
{
    unsigned todo = close_connection(plan) | stop_pairing(plan);
    // While a miner is being given up, something else is stored: see cloud_plan_stored().
    if ((plan->mode == CLOUD_RELEASING) != (mode == CLOUD_RELEASING)) todo |= CLOUD_TODO_SAVE;
    plan->mode = mode;
    plan->pause = 0;
    plan->next_try = now;
    plan->give_up_at = mode == CLOUD_VERIFYING ? now + VERIFY_TIME : mode == CLOUD_RELEASING ? now + RELEASE_TIME : 0;
    return todo;
}

void cloud_plan_start(cloud_plan_t *plan, bool on, bool pools, const char *developer, uint32_t (*dice)(void), uint64_t now)
{
    memset(plan, 0, sizeof(*plan));
    plan->dice = dice;
    plan->on = on;
    plan->pools = pools;
    strncpy(plan->developer, developer ? developer : "", sizeof(plan->developer) - 1);
    plan->mode = resting(plan);
    plan->next_try = now + dice() % (10 * SECONDS);
}

bool cloud_plan_press(cloud_plan_t *plan, cloud_press_t press, uint64_t now, unsigned *todo)
{
    *todo = 0;
    switch (press) {
    case CLOUD_PRESS_VERIFY:
        plan->result = CLOUD_REASON_NONE;
        *todo = go(plan, CLOUD_VERIFYING, now);
        return true;

    case CLOUD_PRESS_CANCEL:
        if (plan->mode != CLOUD_VERIFYING && plan->mode != CLOUD_RELEASING) return false;
        plan->result = CLOUD_REASON_NONE;
        *todo = go(plan, resting(plan), now);
        return true;

    case CLOUD_PRESS_PAIR:
        // The app can only add a miner that the cloud knows, and it is not the one who switches the
        // cloud on: that is a button on the web page. So the page and the screen say what is missing.
        plan->app_waits = !is_verified(plan) || !plan->on;
        if (plan->app_waits || plan->mode == CLOUD_VERIFYING || plan->mode == CLOUD_RELEASING) {
            *todo = CLOUD_TODO_NOT_YET;
            return false;
        }
        // The cloud learns about it from a new hello, so also a good connection starts again.
        plan->result = CLOUD_REASON_NONE;
        *todo = go(plan, CLOUD_WORKING, now) & ~(CLOUD_TODO_NOT_YET | CLOUD_TODO_ADDED);
        plan->app_since = now;
        plan->pairing_until = now + PAIRING_TIME;
        return true;

    case CLOUD_PRESS_CONNECT:
        if (!is_verified(plan) || plan->mode == CLOUD_VERIFYING || plan->mode == CLOUD_RELEASING) return false;
        if (plan->mode == CLOUD_WORKING && plan->open) return true; // it is on its way already
        plan->on = true;
        plan->app_waits = false;
        plan->result = CLOUD_REASON_NONE;
        *todo = go(plan, CLOUD_WORKING, now) | CLOUD_TODO_SAVE;
        return true;

    case CLOUD_PRESS_DISCONNECT:
        plan->on = false;
        plan->result = CLOUD_REASON_NONE;
        *todo = go(plan, CLOUD_OFF, now) | CLOUD_TODO_SAVE;
        return true;

    case CLOUD_PRESS_RELEASE:
        if (!is_verified(plan)) return false;
        plan->result = CLOUD_REASON_NONE;
        *todo = go(plan, CLOUD_RELEASING, now);
        return true;

    case CLOUD_PRESS_ALLOW_POOLS:
    case CLOUD_PRESS_LOCK_POOLS:
        // This has nothing to do with the connection, so nothing else changes.
        plan->pools = press == CLOUD_PRESS_ALLOW_POOLS;
        plan->pools_asked = false;
        *todo = CLOUD_TODO_SAVE;
        return true;
    }
    return false;
}

void cloud_plan_stored(const cloud_plan_t *plan, bool *on, bool *pools)
{
    const bool goes = plan->mode == CLOUD_RELEASING;
    *on = plan->on && !goes;
    *pools = plan->pools && !goes;
}

unsigned cloud_plan_opened(cloud_plan_t *plan, uint64_t now)
{
    if (plan->open) {
        plan->inside = true;
        plan->since = now;
    }
    return 0;
}

/* The miner belongs to nobody. What its owner has allowed is over, too. */
static void forget_owner(cloud_plan_t *plan)
{
    plan->on = plan->pools = plan->pools_asked = false;
    plan->developer[0] = '\0';
}

/* A verification or a goodbye is over, for better or worse. */
static unsigned finished(cloud_plan_t *plan, cloud_reason_t result, uint64_t now)
{
    unsigned todo = 0;
    plan->result = result;
    if (plan->mode == CLOUD_RELEASING && (plan->on || plan->pools)) {
        // Whoever gives a miner away wants it to be silent from now on, also when the cloud did not
        // hear the goodbye. The miner keeps its key, so the owner can press the button again.
        plan->on = plan->pools = plan->pools_asked = false;
        todo = CLOUD_TODO_SAVE;
    }
    return todo | go(plan, resting(plan), now);
}

/* A clear "no". A verification ends with it. A miner at work tries again much later, because the
 * people who run the cloud may change their minds. */
static unsigned no(cloud_plan_t *plan, cloud_reason_t reason, uint64_t now)
{
    if (plan->mode != CLOUD_WORKING) return finished(plan, reason, now);
    const unsigned todo = close_connection(plan);
    plan->result = reason;
    plan->pause = 0;
    try_again_in(plan, PAUSE_REFUSED, now);
    return todo;
}

static unsigned come_back_later(cloud_plan_t *plan, cloud_reason_t reason, uint64_t now)
{
    const unsigned todo = close_connection(plan);
    plan->result = reason;
    back_off(plan, 1u * MINUTES, now);
    return todo;
}

/* These say something about the connection, and are out of date as soon as it works again. The
 * others say how a verification ended, and stay on the web page until somebody presses a button. */
static bool is_about_the_connection(cloud_reason_t reason)
{
    return reason != CLOUD_REASON_DECLINED && reason != CLOUD_REASON_EXPIRED && reason != CLOUD_REASON_NO_EMAIL &&
           reason != CLOUD_REASON_TAKEN && reason != CLOUD_REASON_LIMIT;
}

unsigned cloud_plan_lost(cloud_plan_t *plan, uint64_t now)
{
    if (!plan->open) return 0;
    const bool was_good = plan->good_since && now - plan->good_since >= GOOD_AFTER;
    // There is nobody left to say goodbye to, but the caller still has to clean up.
    const unsigned todo = close_connection(plan);
    if (was_good) {
        // When the cloud gets a new version, every miner loses it in the same second. So come back
        // at some moment of the next minute. After that, it goes on as with every other failure.
        plan->pause = FIRST_PAUSE;
        plan->next_try = now + FIRST_PAUSE + plan->dice() % (CROWD - FIRST_PAUSE + 1);
    } else {
        back_off(plan, 0, now);
    }
    return todo;
}

/* Somebody has erased the flash memory, or a part of it. The cloud would only say that it does not
 * know us, so why ask. */
unsigned cloud_plan_no_key(cloud_plan_t *plan, uint64_t now)
{
    if (!plan->open) return 0;
    forget_owner(plan);
    return finished(plan, CLOUD_REASON_VERIFY, now) | CLOUD_TODO_SAVE;
}

unsigned cloud_plan_refused(cloud_plan_t *plan, int code, uint64_t now)
{
    if (!plan->open) return 0;
    if (code == 3) return come_back_later(plan, CLOUD_REASON_TRY_LATER, now); // too many at once
    // Not one of our miners, or blocked. Asking again right away would only get the same answer.
    return no(plan, CLOUD_REASON_REFUSED, now);
}

unsigned cloud_plan_heard(cloud_plan_t *plan, const cloud_state_t *state, uint64_t now)
{
    if (!plan->open) return 0; // an echo of the last connection
    plan->inside = plan->heard = true;
    plan->state = *state;
    plan->state_at = now;
    if (state->online && !plan->good_since) plan->good_since = now;
    if (!state->online) plan->good_since = 0;
    // A word that this firmware does not know: the cloud is younger than the miner. For a miner at
    // work that is no reason to go away for hours. If it was a goodbye, the connection ends anyway.
    const bool strange = state->reason == CLOUD_REASON_OTHER && plan->mode == CLOUD_WORKING;
    if (state->online || strange || !cloud_reason_is_last_word(state->reason)) {
        if (!state->online) return 0;
        if (is_about_the_connection(plan->result)) plan->result = CLOUD_REASON_NONE;
        if (!plan->pairing_until || plan->app_called) return 0;
        plan->app_called = true;
        plan->pairing_until = now + ADDING_TIME;
        return CLOUD_TODO_READY;
    }

    // From here on the cloud has said its last word, and what follows is always a goodbye.
    switch (state->reason) {
    case CLOUD_REASON_WELCOME: {
        if (plan->mode != CLOUD_VERIFYING) break;
        // The cloud always sends a name. If it did not, the miner would think that it is not
        // verified, so any text is better than none.
        const char *name = state->developer[0] ? state->developer : "verified";
        // A miner that was passed on without a reset: what the last owner has allowed is not the word of
        // the new one.
        if (is_verified(plan) && strcmp(plan->developer, name) != 0) plan->pools = false;
        plan->on = true;
        plan->app_waits = plan->pools_asked = false;
        strcpy(plan->developer, name);
        return finished(plan, CLOUD_REASON_WELCOME, now) | CLOUD_TODO_KEEP_KEY | CLOUD_TODO_SAVE | CLOUD_TODO_LOCK_OUT;
    }

    case CLOUD_REASON_VERIFY:   // "I do not know your key"
    case CLOUD_REASON_RELEASED: // "your place is free now"
        // For a miner that gives up its place, both mean that it is done. For a miner at work, the
        // first one can be true, or it can be a mistake at the other end; and one mistake there must
        // not switch off every miner for good. So it stays on, tells its owner, and asks again later.
        if (plan->mode != CLOUD_RELEASING) break;
        forget_owner(plan);
        return finished(plan, CLOUD_REASON_RELEASED, now) | CLOUD_TODO_FORGET | CLOUD_TODO_SAVE;

    case CLOUD_REASON_TRY_LATER:
        if (plan->mode == CLOUD_VERIFYING) break; // tell the owner, who can press the button again
        return come_back_later(plan, CLOUD_REASON_TRY_LATER, now);

    case CLOUD_REASON_ELSEWHERE:
        if (plan->mode == CLOUD_WORKING) {
            const unsigned todo = close_connection(plan);
            plan->result = CLOUD_REASON_ELSEWHERE;
            plan->pause = 0;
            try_again_in(plan, 2 * PAUSE_ELSEWHERE, now);
            return todo;
        }
        break;

    default:
        break;
    }
    // Declined, expired, taken, blocked ... Or a word that makes no sense at this point.
    return no(plan, state->reason, now);
}

unsigned cloud_plan_in_app(cloud_plan_t *plan, bool added, uint64_t now)
{
    if (!added) return plan->pairing_until ? 0 : CLOUD_TODO_NOT_YET; // the app is adding it again already
    // Being in an app closes Bluetooth for new phones. The cloud cannot do that on its own: it takes an
    // app that has asked for this miner at home a moment ago.
    if (!plan->app_since || now - plan->app_since > LATE_NEWS) return 0;
    plan->app_called = false;
    plan->pairing_until = 0;
    return CLOUD_TODO_ADDED;
}

unsigned cloud_plan_tick(cloud_plan_t *plan, bool network, uint64_t now, uint32_t *wait)
{
    uint64_t next = now + IDLE;
    unsigned todo = 0;

    // Too late for the app. The next hello is an ordinary one again.
    if (plan->pairing_until && now >= plan->pairing_until) todo |= stop_pairing(plan);

    if (plan->give_up_at && now >= plan->give_up_at) {
        todo |= finished(plan, plan->mode == CLOUD_VERIFYING ? CLOUD_REASON_EXPIRED : CLOUD_REASON_UNREACHABLE, now);
    }
    if (plan->open && !plan->heard && now >= plan->since + (plan->inside ? SILENCE : DOOR_TIME)) {
        todo |= cloud_plan_lost(plan, now);
    }
    if (plan->mode != CLOUD_OFF && !plan->open) {
        if (!network) {
            // The Wi-Fi is down. That is not the fault of the cloud, so nothing is counted, and
            // when the network is back the miner is, too. But "not now" stays "not now".
            if (plan->pause && plan->result != CLOUD_REASON_TRY_LATER) {
                plan->pause = 0;
                plan->next_try = now;
            }
            next = now + 1 * SECONDS;
        } else if (now >= plan->next_try) {
            plan->open = true;
            plan->inside = plan->heard = false;
            plan->since = now;
            todo |= CLOUD_TODO_CONNECT;
        } else if (plan->next_try < next) {
            next = plan->next_try;
        }
    }
    if (plan->open && !plan->heard) {
        const uint64_t limit = plan->since + (plan->inside ? SILENCE : DOOR_TIME);
        if (limit < next) next = limit;
    }
    if (plan->give_up_at && plan->give_up_at < next) next = plan->give_up_at;
    if (plan->pairing_until && plan->pairing_until < next) next = plan->pairing_until;
    *wait = next > now ? (uint32_t)(next - now) : 0;
    return todo;
}

uint32_t cloud_plan_code_seconds(const cloud_plan_t *plan, uint64_t now)
{
    if (plan->state.reason != CLOUD_REASON_CONFIRM) return 0;
    const uint64_t gone = (now - plan->state_at) / 1000;
    return gone < plan->state.seconds ? plan->state.seconds - (uint32_t)gone : 0;
}
