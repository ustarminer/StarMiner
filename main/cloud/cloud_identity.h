/*
 * cloud_identity.h - the key of this miner, and what it remembers about the cloud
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
 * How does the cloud know that it is talking to your miner, and not to somebody who has read the
 * serial number on the sticker? The miner makes a secret for itself: 32 random bytes, made when
 * you verify it, stored in its own flash memory and never sent anywhere. What travels is a key
 * that is calculated from the secret (cloud_make_key in cloud_protocol.h).
 *
 * This firmware is open, so everybody can see how that is done. It does not matter. The recipe is
 * public, the 32 bytes are not, and every miner has its own.
 *
 * What about somebody who has the miner on the table? They can read the flash memory over USB and
 * copy the secret. So a copy proves nothing more than "I had this miner on my table once". The
 * cloud gives both of them one single place, the web page of your miner tells you when the key is
 * in use somewhere else, and one click on "Make a new key" makes the copy worthless. Whoever clicks
 * first keeps the place, though. If that was not you, a person at the other end has to sort it out.
 *
 * What survives what:
 *
 *                            secret     "cloud on", developer, what the app may do
 *     power cut              stays      stay
 *     new firmware           stays      stay
 *     factory reset          stays      gone: the next owner starts at the beginning
 *     "give up this miner"   gone       gone
 *     flash memory erased    gone       gone
 *
 * The secret survives a factory reset for the sake of the next owner. With it, the miner can show
 * that it is really there, and the cloud lets the new owner take over the place of the former one.
 *
 * Only the task in cloud_link.c calls these functions, with two exceptions at the end.
 */

#ifndef CLOUD_IDENTITY_H
#define CLOUD_IDENTITY_H

#include <stdbool.h>

#include "cloud_protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Reads everything from the flash memory. Without anything in there, the cloud is off. False when
 * the flash memory did not answer; then it is worth another try. */
bool cloud_identity_load(bool *on, bool *pools, char developer[CLOUD_DEVELOPER_SIZE]);

/* The key that is good now. False when the miner has none. */
bool cloud_identity_key(const char *host, char key[CLOUD_KEY_SIZE]);

/*
 * The key for a verification. It is a new one, and it lives in memory only, next to the old one,
 * until cloud_identity_keep_new_key says that the verification has worked. Asked again before
 * that, it returns the same key: the owner may still be looking for the phone, and the cloud knows
 * by the key which code belongs to this miner.
 */
bool cloud_identity_new_key(const char *host, char key[CLOUD_KEY_SIZE]);
bool cloud_identity_keep_new_key(void);

/* Deletes the secret for good. */
bool cloud_identity_forget_key(void);

/* Stores whether the cloud is on, whether the app may change the pools through it, and who has
 * verified this miner. */
bool cloud_identity_save(bool on, bool pools, const char *developer);

/* The last three are false when the flash memory did not take it. Nothing is lost then: as long as
 * there is something unsaved, ask for it to be stored again from time to time. */
bool cloud_identity_is_unsaved(void);
bool cloud_identity_store(void);

/*
 * For the factory reset. These two can be called from every task. After the first one, nothing is
 * stored any more until the miner starts again, and the second one says that it has come so far.
 */
void cloud_identity_factory_reset(void);
bool cloud_identity_is_resetting(void);

#ifdef __cplusplus
}
#endif

#endif /* CLOUD_IDENTITY_H */
