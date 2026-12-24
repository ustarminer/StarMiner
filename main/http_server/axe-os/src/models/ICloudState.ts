/*
 * Part of the StarMiner firmware, a modified version of ESP-Miner
 * (https://github.com/bitaxeorg/ESP-Miner).
 *
 * Copyright (C) 2026 StarMiner, https://github.com/ustarminer
 * Written by SatSmith, https://github.com/satsmith
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

/** What the miner says about its connection to the cloud: GET /api/system/cloud. */
export interface ICloudState {
  /** False when the firmware was built without the address of a cloud. */
  available: boolean;
  /** False while the miner has no Wi-Fi. */
  network: boolean;
  mode: 'off' | 'working' | 'verifying' | 'releasing';
  /** The owner wants the cloud. */
  on: boolean;
  online: boolean;
  /** The GitHub name of the person who verified this miner, or nothing. */
  developer: string;
  /** What is going on right now, such as 'connecting' or 'confirm'. */
  reason: string;
  /** How the last attempt has ended, such as 'declined'. The list is in cloud_protocol.c. */
  result: string;
  /** The app tried to add this miner, but nobody has verified it yet. */
  appWaits: boolean;
  /** The owner lets the app change the pools through the cloud. */
  poolsAllowed: boolean;
  /** The app has tried that without being allowed to. */
  poolsAsked: boolean;
  /** The miner has not been able to store the last change yet, and keeps trying. */
  unsaved: boolean;
  /** Where the code has to be entered, the code, and how many seconds it is still good. */
  link: string;
  code: string;
  seconds: number;
  /** Seconds until the next attempt. */
  retry: number;
  serialNumber: string;
  /** The app has this miner in its list. */
  inApp: boolean;
}

export type CloudAction = 'verify' | 'cancel' | 'connect' | 'disconnect' | 'release' | 'allow-pools' | 'lock-pools';
