/*
 * cloud_link.c - the connection to the StarMiner Cloud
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
 * The overview is in cloud_link.h.
 *
 * Who runs where:
 *
 *     the task "cloud"      owns everything in here. It may wait for the network or for the flash
 *                           memory as long as it likes, because nobody waits for it.
 *     the task of esp-mqtt  calls on_event(). It must never wait for the task "cloud": that one
 *                           may be in the middle of closing the connection, and then it is waiting
 *                           for esp-mqtt to finish. The two would wait for each other for ever.
 *     everybody else        leaves a note with cloud_link_press() and reads cloud_link_view().
 *
 * There is a fresh MQTT client for every connection, and the automatic reconnect of the library is
 * off. How long to wait is not a question of the network here: the cloud may have said "not you",
 * and then five seconds later is just rude. So the plan decides (cloud_plan.c).
 */

#include "cloud_link.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "errcode.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mbedtls/platform_util.h"
#include <mqtt_client.h> // the one of ESP-IDF; the firmware has another file with this name

#include "cloud_identity.h"

static const char *TAG = "cloud";

#define NOTES 12
#define STACK_SIZE 8192
#define PRIORITY 4 // below everything that has to do with mining

#define REPORT_EVERY 15000u
#define REPORT_OFTEN 5000u
#define OFTEN_FOR 30000u
#define REPORT_GAP 2000u // never faster than this, no matter who is asking

#define LETTERS_PER_MINUTE 120u          // the cloud needs less than half of that
#define STORE_AGAIN 10000u               // when the flash memory did not take something
#define CLOCK_LIFE (60u * 60u * 1000u)   // see cloud_clock()

/* ---- notes and signals ----------------------------------------------------------------------- */

/* A message from the cloud, copied, because esp-mqtt needs its buffer back. */
typedef struct {
    uint32_t connection; // which one it came through
    cloud_topic_t topic;
    size_t length;
    char text[];
} letter_t;

typedef struct {
    enum { NOTE_WAKE_UP, NOTE_LETTER, NOTE_PRESS, NOTE_RESET } kind;
    cloud_press_t press;
    cloud_ticks_t ticks;
    letter_t *letter;
} note_t;

/* What happens to the connection. A note can get lost when there is no room for it, and these must
 * not get lost, so they are bits. */
enum { OPENED = 1, LOST = 2, REFUSED = 4, REFUSED_CODE = 8 };

static atomic_uint s_signals;
static atomic_bool s_report_wanted, s_often_wanted;

static QueueHandle_t s_notes;
static SemaphoreHandle_t s_view_lock;

/* Everything else belongs to the task. It is in the external memory, there is enough of that. */
typedef struct {
    const cloud_miner_t *miner;
    cloud_plan_t plan;
    cloud_guard_t guard;
    cloud_command_t command;

    char id[72];
    esp_mqtt_client_handle_t client;
    uint32_t connection;
    cloud_ticks_t ticks; // the boxes on the web page
    bool reset;        // a factory reset has begun: nothing any more until the next start
    uint64_t clock, clock_since; // see cloud_clock()
    uint64_t last_report, next_report, often_until;
    uint32_t tries;
    uint64_t last_word;

    // Only the task of esp-mqtt uses these two, and there is one of those at a time.
    uint64_t letters_since;
    uint32_t letters;

    // For the others, behind s_view_lock.
    cloud_view_t view;
    uint64_t view_code_until, view_next_try;
} link_t;

static link_t *s_link;

static uint64_t uptime(void)
{
    return (uint64_t)esp_timer_get_time() / 1000u;
}

static void report_soon(uint64_t now)
{
    const uint64_t earliest = s_link->last_report ? s_link->last_report + REPORT_GAP : now;
    const uint64_t at = earliest > now ? earliest : now;
    if (at < s_link->next_report) s_link->next_report = at;
}

/*
 * The clock that the app signs its commands with. It runs in milliseconds, and it starts at a
 * random number: a new one for every connection, and after an hour at the latest.
 *
 * Why not simply at zero? Every signature is good for one moment of this clock. If the clock came
 * by the same moment again, after a restart for example, a recorded command would be good again,
 * too. With 900,000,000,000,000 numbers to start from, that will not happen.
 *
 * And why a new one every hour? The app only knows what the cloud tells it about this clock. A cloud
 * that lies could name a moment of next week, let the app sign for it, and keep the signature until
 * then. It cannot do that when nobody knows what the clock will say in an hour.
 */
static uint64_t cloud_clock(void)
{
    const uint64_t now = uptime();
    if (!s_link->clock || now - s_link->clock_since >= CLOCK_LIFE) {
        const uint64_t lowest = 1ull << 32, highest = 900000000000000ull;
        s_link->clock = lowest + ((uint64_t)esp_random() << 32 | esp_random()) % (highest - lowest);
        s_link->clock_since = now;
        report_soon(now); // this is where the app reads the clock
    }
    return s_link->clock + now;
}

/* ---- the task of esp-mqtt -------------------------------------------------------------------- */

static void raise_flag(unsigned what)
{
    atomic_fetch_or(&s_signals, what);
    // If there is no room for this note, the task has plenty to do and is awake anyway.
    const note_t note = {.kind = NOTE_WAKE_UP};
    xQueueSend(s_notes, &note, 0);
}

static void take_letter(const esp_mqtt_event_t *event)
{
    // Our cloud sends short messages, in one piece, and never one that has been lying around.
    if (event->retain || event->current_data_offset || event->data_len != event->total_data_len ||
        event->data_len <= 0 || event->data_len > CLOUD_MESSAGE_MAX) {
        return;
    }
    const cloud_topic_t topic = cloud_match_topic(s_link->id, event->topic, (size_t)event->topic_len);
    if (topic == CLOUD_TOPIC_NONE) return;

    const uint64_t now = uptime();
    if (now - s_link->letters_since >= 60000u) {
        s_link->letters_since = now;
        s_link->letters = 0;
    }
    if (++s_link->letters > LETTERS_PER_MINUTE) return; // somebody is trying to keep us busy

    letter_t *letter = heap_caps_malloc(sizeof(*letter) + (size_t)event->data_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!letter) return;
    letter->connection = s_link->connection;
    letter->topic = topic;
    letter->length = (size_t)event->data_len;
    memcpy(letter->text, event->data, letter->length);
    const note_t note = {.kind = NOTE_LETTER, .letter = letter};
    if (xQueueSend(s_notes, &note, 0) != pdTRUE) free(letter);
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    (void)base;
    const esp_mqtt_event_t *event = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        raise_flag(OPENED);
        break;
    case MQTT_EVENT_DISCONNECTED:
        raise_flag(LOST);
        break;
    case MQTT_EVENT_DATA:
        take_letter(event);
        break;
    case MQTT_EVENT_ERROR: {
        const esp_mqtt_error_codes_t *error = event->error_handle;
        if (!error) break;
        if (error->error_type == MQTT_ERROR_TYPE_CONNECTION_REFUSED) {
            raise_flag(REFUSED | REFUSED_CODE * ((unsigned)error->connect_return_code & 0xff));
        } else if (error->esp_tls_cert_verify_flags) {
            ESP_LOGE(TAG, "this is not our cloud: its certificate is wrong (0x%x)", error->esp_tls_cert_verify_flags);
        }
        break;
    }
    default:
        break;
    }
}

/* ---- sending ------------------------------------------------------------------------------- */

/* Sends a text and frees it. False when there was no text, or no way to send it. */
static bool say(const char *name, int qos, char *text)
{
    char topic[CLOUD_TOPIC_SIZE];
    const bool ok = text && s_link->client && cloud_make_topic(s_link->id, name, topic) &&
                    esp_mqtt_client_publish(s_link->client, topic, text, 0, qos, 0) >= 0;
    free(text);
    return ok;
}

static char *make_first_message(void)
{
    char *info = s_link->miner->get_info(), *text = NULL;
    if (s_link->plan.mode == CLOUD_VERIFYING) {
        char previous[CLOUD_KEY_SIZE];
        const bool has_one = cloud_identity_key(s_link->miner->host, previous);
        text = cloud_make_verify(info, s_link->ticks.news, s_link->ticks.terms, has_one ? previous : NULL);
        mbedtls_platform_zeroize(previous, sizeof(previous));
    } else {
        uint8_t mac[6] = {0};
        char address[18];
        esp_read_mac(mac, ESP_MAC_BT);
        snprintf(address, sizeof(address), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        text = cloud_make_hello(info, s_link->plan.pairing_until != 0, address);
    }
    free(info);
    return text;
}

/* We are in. Say which of the two channels we listen to, and then what we want. */
static bool greet(void)
{
    char command[CLOUD_TOPIC_SIZE], state[CLOUD_TOPIC_SIZE];
    if (!cloud_make_topic(s_link->id, "command", command) || !cloud_make_topic(s_link->id, "state", state)) return false;
    const esp_mqtt_topic_t topics[] = {{.filter = command, .qos = 0}, {.filter = state, .qos = 0}};
    if (esp_mqtt_client_subscribe_multiple(s_link->client, topics, 2) < 0) return false;
    if (s_link->plan.mode == CLOUD_RELEASING) return say("release", 1, strdup("{}"));
    return say(s_link->plan.mode == CLOUD_VERIFYING ? "verify" : "hello", 1, make_first_message());
}

static bool is_online(void)
{
    return s_link->plan.mode == CLOUD_WORKING && s_link->plan.inside && s_link->plan.state.online;
}

static void report(uint64_t now)
{
    char *heart = s_link->miner->get_report();
    say("status", 0, cloud_make_status(heart, cloud_clock()));
    free(heart);
    s_link->last_report = now;
    s_link->next_report = now + (now < s_link->often_until ? REPORT_OFTEN : REPORT_EVERY);
}

/* ---- the connection -------------------------------------------------------------------------- */

static void hang_up(void)
{
    if (!s_link->client) return;
    esp_mqtt_client_destroy(s_link->client); // says goodbye first, if there is somebody to say it to
    s_link->client = NULL;
    s_link->connection++; // whatever is still on its way belongs to the past
    atomic_store(&s_signals, 0);
}

static bool dial(const char *key)
{
    const cloud_miner_t *miner = s_link->miner;
    const esp_mqtt_client_config_t config = {
        .broker = {
            .address = {.hostname = miner->host, .port = miner->port, .transport = MQTT_TRANSPORT_OVER_SSL},
            // The certificate has to come from one of the authorities that every browser knows, and
            // it has to be for this name. There is no switch to turn this off, not even for a test.
            .verification = {.crt_bundle_attach = esp_crt_bundle_attach},
        },
        .credentials = {
            .username = s_link->id,
            .client_id = s_link->id,
            .authentication = {.password = key},
        },
        // Ten seconds without an answer, and the message goes out again. The library would do that every
        // second, and a cloud that is busy because everybody comes back at once would get even more to do.
        .session = {.keepalive = 60, .protocol_ver = MQTT_PROTOCOL_V_3_1_1, .message_retransmit_timeout = 10000},
        .network = {.disable_auto_reconnect = true, .timeout_ms = 10000},
        .task = {.priority = PRIORITY},
        .buffer = {.size = CLOUD_MESSAGE_MAX + 256, .out_size = 1024},
        .outbox = {.limit = 16 * 1024},
    };
    s_link->client = esp_mqtt_client_init(&config);
    return s_link->client &&
           esp_mqtt_client_register_event(s_link->client, MQTT_EVENT_ANY, on_event, NULL) == ESP_OK &&
           esp_mqtt_client_start(s_link->client) == ESP_OK;
}

static unsigned connect_now(uint64_t now)
{
    s_link->tries++;
    if (!s_link->miner->get_id(s_link->id, sizeof(s_link->id))) {
        ESP_LOGE(TAG, "this miner has no identifier");
        return cloud_plan_refused(&s_link->plan, 5, now); // the cloud would say the same: not one of ours
    }
    char key[CLOUD_KEY_SIZE];
    const bool has_key = s_link->plan.mode == CLOUD_VERIFYING ? cloud_identity_new_key(s_link->miner->host, key)
                                                              : cloud_identity_key(s_link->miner->host, key);
    if (!has_key && s_link->plan.mode != CLOUD_VERIFYING) return cloud_plan_no_key(&s_link->plan, now);
    s_link->clock = 0; // a new one for every connection
    const bool ok = has_key && dial(key);
    mbedtls_platform_zeroize(key, sizeof(key));
    if (ok) return 0;
    ESP_LOGE(TAG, "cannot start a connection, probably there is no memory left");
    return cloud_plan_lost(&s_link->plan, now);
}

/* ---- what the others can see ------------------------------------------------------------------- */

static void show(void)
{
    const cloud_plan_t *plan = &s_link->plan;
    const uint64_t now = uptime();
    cloud_view_t view = {
        .started = true,
        .on = plan->on,
        .online = is_online(),
        .app_waits = plan->app_waits,
        .pools = plan->pools,
        .pools_asked = plan->pools_asked,
        .unsaved = cloud_identity_is_unsaved(),
        .mode = plan->mode,
        .result = plan->result,
        .last_word = s_link->last_word,
        .failures = plan->open && s_link->tries ? s_link->tries - 1 : s_link->tries,
    };
    strcpy(view.developer, plan->developer);
    uint64_t code_until = 0, next_try = 0;
    if (plan->mode != CLOUD_OFF && !view.online) {
        if (plan->open) {
            const bool said_nothing = !plan->heard || plan->state.reason == CLOUD_REASON_NONE;
            view.reason = said_nothing ? CLOUD_REASON_CONNECTING : plan->state.reason;
        } else if (now < plan->next_try && (plan->pause || plan->result != CLOUD_REASON_NONE)) {
            // Waiting. Either the cloud has told us why, or nobody was there.
            view.reason = plan->result != CLOUD_REASON_NONE ? plan->result : CLOUD_REASON_UNREACHABLE;
            next_try = plan->next_try;
        } else {
            view.reason = CLOUD_REASON_CONNECTING;
        }
        if (view.reason == CLOUD_REASON_CONFIRM) {
            strcpy(view.link, plan->state.link);
            strcpy(view.code, plan->state.code);
            code_until = now + 1000ull * cloud_plan_code_seconds(plan, now);
        }
    }
    xSemaphoreTake(s_view_lock, portMAX_DELAY);
    s_link->view = view;
    s_link->view_code_until = code_until;
    s_link->view_next_try = next_try;
    xSemaphoreGive(s_view_lock);
}

/* ---- doing what the plan says ------------------------------------------------------------------ */

static void carry_out(unsigned todo, uint64_t now)
{
    while (todo) {
        show(); // the next lines can take seconds, and the web page should not have to wait for them
        if (todo & CLOUD_TODO_KEEP_KEY) cloud_identity_keep_new_key();
        if (todo & CLOUD_TODO_FORGET) cloud_identity_forget_key();
        if (todo & CLOUD_TODO_SAVE) {
            bool on, pools;
            cloud_plan_stored(&s_link->plan, &on, &pools);
            cloud_identity_save(on, pools, s_link->plan.developer);
        }
        if (todo & CLOUD_TODO_CLOSE) hang_up();
        if (todo & CLOUD_TODO_LOCK_OUT) s_link->miner->lock_app_out();
        if (todo & CLOUD_TODO_NOT_YET) s_link->miner->set_app(CLOUD_APP_OUT);
        if (todo & CLOUD_TODO_READY) s_link->miner->set_app(CLOUD_APP_READY);
        if (todo & CLOUD_TODO_ADDED) s_link->miner->set_app(CLOUD_APP_IN);
        todo = todo & CLOUD_TODO_CONNECT ? connect_now(now) : 0;
    }
}

static void obey(const letter_t *letter)
{
    const cloud_miner_t *miner = s_link->miner;
    cloud_command_t *command = &s_link->command;
    cloud_limits_t limits = {0};
    miner->get_limits(&limits);
    limits.pools = s_link->plan.pools;
    if (!is_online() || !cloud_parse_command(letter->text, letter->length, &limits, command)) return;

    char app_key[96] = "";
    const bool has_key = miner->get_app_key(app_key, sizeof(app_key));
    int code = cloud_check_command(&s_link->guard, command, s_link->id, has_key ? app_key : NULL, cloud_clock());
    mbedtls_platform_zeroize(app_key, sizeof(app_key));
    if (code == CLOUD_IGNORE) return;
    if (command->kind == CLOUD_KIND_HEART) { // "are you there?" - the answer is a report
        report_soon(uptime());
        return;
    }

    // The owner has signed this and has not allowed it at home. The app can only say "not supported",
    // so the web page says the rest.
    if (code == ERR_UNSUPPORTED && command->kind == CLOUD_KIND_ORDER) s_link->plan.pools_asked = true;

    char *handled = NULL;
    if (code == ERR_OK && command->kind == CLOUD_KIND_ORDER) {
        handled = miner->handle(command->path, command->param);
        if (!handled) code = ERR_FAIL;
    }
    ESP_LOGI(TAG, "%s: %d", command->path, code);
    say("result", 1, cloud_make_result(command, code, handled, cloud_clock()));
    free(handled);
    if (code != ERR_OK) return;
    if (command->kind == CLOUD_KIND_ADDED || command->kind == CLOUD_KIND_REMOVED) {
        carry_out(cloud_plan_in_app(&s_link->plan, command->kind == CLOUD_KIND_ADDED, uptime()), uptime());
    }
    // The app shows the new state only when it sees it in a report.
    if (command->kind == CLOUD_KIND_ORDER) {
        s_link->often_until = uptime() + OFTEN_FOR;
        report_soon(uptime());
    }
}

static void read_state(const letter_t *letter, uint64_t now)
{
    cloud_state_t state;
    if (!cloud_parse_state(letter->text, letter->length, &state)) return;
    const bool was_online = is_online();
    s_link->last_word = now;
    ESP_LOGI(TAG, "%s %s", state.online ? "online" : "not online", cloud_reason_name(state.reason));
    const unsigned todo = cloud_plan_heard(&s_link->plan, &state, now);
    if (is_online() && !was_online) {
        s_link->tries = 0;
        s_link->often_until = now + OFTEN_FOR;
        report_soon(now);
    }
    carry_out(todo, now);
}

static void read_note(const note_t *note)
{
    const uint64_t now = uptime();
    unsigned todo = 0;
    switch (note->kind) {
    case NOTE_WAKE_UP:
        break;
    case NOTE_LETTER:
        if (note->letter->connection == s_link->connection && s_link->client) {
            if (note->letter->topic == CLOUD_TOPIC_STATE) read_state(note->letter, now);
            else obey(note->letter);
        }
        free(note->letter);
        break;
    case NOTE_PRESS:
        if (s_link->reset) break;
        if (note->press == CLOUD_PRESS_VERIFY) s_link->ticks = note->ticks;
        if (cloud_plan_press(&s_link->plan, note->press, now, &todo)) s_link->tries = 0;
        carry_out(todo, now);
        break;
    case NOTE_RESET:
        s_link->reset = true;
        hang_up();
        cloud_plan_start(&s_link->plan, false, false, "", esp_random, now);
        break;
    }
}

/* ---- the task "cloud" ------------------------------------------------------------------------ */

static void cloud_task(void *arg)
{
    (void)arg;
    bool on, pools;
    char developer[CLOUD_DEVELOPER_SIZE];
    // Without an answer from the flash memory, the miner would call itself new, and the next button would
    // store that over the name of its owner. So it asks until it knows, and takes no button before.
    for (int i = 0; !cloud_identity_load(&on, &pools, developer); i++) vTaskDelay(pdMS_TO_TICKS(i < 30 ? 1000 : 60000));
    cloud_plan_start(&s_link->plan, on, pools, developer, esp_random, uptime());
    uint64_t store_at = 0;

    for (;;) {
        uint64_t now = uptime();

        // The order matters. "Opened" comes before the messages of that connection, and "lost"
        // comes after them: the last word of the cloud is often the most important one.
        const uint32_t connection = s_link->connection;
        const unsigned signals = atomic_exchange(&s_signals, 0);
        if (signals & OPENED) {
            carry_out(cloud_plan_opened(&s_link->plan, now), now);
            if (s_link->client && !greet()) carry_out(cloud_plan_lost(&s_link->plan, now), now);
        }
        note_t note;
        while (xQueueReceive(s_notes, &note, 0) == pdTRUE) read_note(&note);

        now = uptime();
        if (connection == s_link->connection) {
            unsigned todo = 0;
            if (signals & REFUSED) todo = cloud_plan_refused(&s_link->plan, (int)(signals / REFUSED_CODE), now);
            else if (signals & LOST) todo = cloud_plan_lost(&s_link->plan, now);
            carry_out(todo, now);
        }

        uint32_t wait;
        carry_out(cloud_plan_tick(&s_link->plan, s_link->miner->has_network(), now, &wait), now);

        const bool wanted = atomic_exchange(&s_report_wanted, false);
        if (atomic_exchange(&s_often_wanted, false)) s_link->often_until = now + OFTEN_FOR;
        if (is_online()) {
            if (wanted) report_soon(now);
            if (now < s_link->often_until) {
                const uint64_t soon = s_link->last_report + REPORT_OFTEN;
                if (soon < s_link->next_report) s_link->next_report = soon;
            }
            if (now >= s_link->next_report) report(now);
            const uint64_t until = s_link->next_report > now ? s_link->next_report - now : 0;
            if (until < wait) wait = (uint32_t)until;
        }
        if (cloud_identity_is_unsaved()) {
            if (now >= store_at) {
                cloud_identity_store();
                store_at = now + STORE_AGAIN;
            }
            if (wait > STORE_AGAIN) wait = STORE_AGAIN;
        }
        show();
        // A flag that came after we looked has left a note, but the loop above may have taken that note
        // away together with the others. So look once more before going to sleep.
        if (!atomic_load(&s_signals)) xQueuePeek(s_notes, &note, pdMS_TO_TICKS(wait) + 1);
    }
}

/* ---- for the others ---------------------------------------------------------------------------- */

bool cloud_link_start(const cloud_miner_t *miner)
{
    if (s_link) return true;
    link_t *link = heap_caps_calloc(1, sizeof(*link), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_notes = xQueueCreate(NOTES, sizeof(note_t));
    s_view_lock = xSemaphoreCreateMutex();
    if (!link || !s_notes || !s_view_lock || !cloud_host_is_valid(miner->host)) {
        ESP_LOGE(TAG, "cannot start");
        if (s_notes) vQueueDelete(s_notes);
        if (s_view_lock) vSemaphoreDelete(s_view_lock);
        s_notes = NULL;
        s_view_lock = NULL;
        free(link);
        return false;
    }
    link->miner = miner;
    s_link = link;
    if (xTaskCreateWithCaps(cloud_task, "cloud", STACK_SIZE, NULL, PRIORITY, NULL, MALLOC_CAP_SPIRAM) == pdPASS) return true;
    ESP_LOGE(TAG, "cannot start the task");
    s_link = NULL;
    free(link);
    return false;
}

void cloud_link_view(cloud_view_t *view)
{
    memset(view, 0, sizeof(*view));
    if (!s_link) return;
    xSemaphoreTake(s_view_lock, portMAX_DELAY);
    *view = s_link->view;
    const uint64_t code_until = s_link->view_code_until, next_try = s_link->view_next_try;
    xSemaphoreGive(s_view_lock);
    // These three change without the task noticing. When the cloud is off, it sleeps for a minute.
    view->network = s_link->miner->has_network();
    const uint64_t now = uptime();
    if (code_until > now) view->seconds = (uint32_t)((code_until - now) / 1000u);
    if (next_try > now) view->retry = (uint32_t)((next_try - now + 999u) / 1000u);
}

static bool leave_note(const note_t *note)
{
    return s_link && xQueueSend(s_notes, note, pdMS_TO_TICKS(200)) == pdTRUE;
}

bool cloud_link_press(cloud_press_t press, cloud_ticks_t ticks)
{
    return leave_note(&(note_t){.kind = NOTE_PRESS, .press = press, .ticks = ticks});
}

bool cloud_link_report_now(void)
{
    cloud_view_t view;
    cloud_link_view(&view);
    if (!view.online) return false;
    atomic_store(&s_report_wanted, true);
    raise_flag(0);
    return true;
}

void cloud_link_report_often(void)
{
    if (!s_link) return;
    atomic_store(&s_often_wanted, true);
    raise_flag(0);
}

void cloud_link_factory_reset(void)
{
    cloud_identity_factory_reset();
    leave_note(&(note_t){.kind = NOTE_RESET});
}
