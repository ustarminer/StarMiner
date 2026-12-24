/*
 * The page "Cloud": who this miner belongs to, and whether the StarMiner app can reach it from
 * outside.
 *
 * The miner decides everything. This page asks it for its state every few seconds, shows what it
 * says, and has five buttons and a switch. That is why the page can be closed and opened again at any
 * time, also in the middle of a verification.
 *
 * Part of the StarMiner firmware, a modified version of ESP-Miner
 * (https://github.com/bitaxeorg/ESP-Miner).
 *
 * Copyright (C) 2026 StarMiner, https://github.com/ustarminer
 * Written by SatSmith, https://github.com/satsmith
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

import { HttpErrorResponse } from '@angular/common/http';
import { Component, OnDestroy, OnInit } from '@angular/core';
import { ToastrService } from 'ngx-toastr';
import { Subscription, timer } from 'rxjs';
import { CloudAction, ICloudState } from 'src/models/ICloudState';

import { CloudService } from '../../services/cloud.service';

const SUPPORT = 'support@ustarminer.com';

/** The version of the terms of use on this page. The cloud keeps in mind who has accepted which one. The same text is in main/cloud/TERMS.md. */
export const TERMS = 1;

/** What the last word of the cloud means for the owner of the miner. */
const NOTICES: Record<string, string> = {
  'verify': 'The cloud does not know the key of this miner. Please verify it again.',
  'declined': 'The request was declined at GitHub. Nothing has changed.',
  'expired': 'The code has expired. Please try again.',
  'no-email': 'Your GitHub account has no verified e-mail address. Please verify one at GitHub, then try again.',
  'taken': `Another account has already verified this miner. Is it yours? Then write to ${SUPPORT} and name its serial number.`,
  'limit': `Your account has as many miners as one account can have. Give up one of them first, or write to ${SUPPORT}.`,
  'blocked': `This miner or your account is blocked. Please write to ${SUPPORT}.`,
  'refused': `The cloud service is not available for this miner. It is for genuine StarMiner miners that use their own serial number. Your miner keeps mining, and this page works as before. Do you think this is a mistake? Then please write to ${SUPPORT} and name the serial number.`,
  'try-later': 'The cloud is very busy right now.',
  'released': 'Done. The cloud has forgotten this miner, and its next owner can verify it.',
  'elsewhere': 'The key of this miner is in use in another place. If that is not you, make a new key: the old one stops working at once.',
  'service-not-reachable': 'The cloud does not answer.',
  'other': 'The cloud says something that this firmware does not know. Please look for an update.'
};

/** With these, a miner that is off and still has a developer has tried to give up its place. */
const GOODBYES = ['service-not-reachable', 'try-later', 'refused', 'blocked', 'elsewhere', 'other'];

/** "Give up this miner" has not reached the cloud. The miner is silent, but it still has its place. */
const NOT_GIVEN_UP = 'The miner is disconnected, but the cloud has not forgotten it yet. If you want to give it up, please try again later, before you pass the miner on.';

/** The app has tried to change the pools through the cloud, and it can only say "not supported". */
const POOLS_ASKED = 'Your app wanted to change the pools, and the miner has refused, because you have not allowed that yet. Was it you? Then allow it below, and try again in the app.';

@Component({
  selector: 'app-cloud',
  templateUrl: './cloud.component.html',
  styleUrls: ['./cloud.component.scss']
})
export class CloudComponent implements OnInit, OnDestroy {

  state?: ICloudState;
  reachable = true;
  news = false;

  /** The owner promises that this is a genuine miner, and accepts the terms of use. Without that, the button does nothing. */
  promised = false;
  showTerms = false;
  readonly support = SUPPORT;

  /** Which question is open: "make a new key?" or "really give it up?" */
  question?: 'new-key' | 'release';

  private clock?: Subscription;
  private request?: Subscription;
  private receivedAt = 0;
  private nextLook = 0;

  constructor(
    private cloudService: CloudService,
    private toastr: ToastrService
  ) { }

  ngOnInit(): void {
    this.clock = timer(0, 1000).subscribe(() => {
      if (Date.now() >= this.nextLook) this.look();
    });
  }

  ngOnDestroy(): void {
    this.clock?.unsubscribe();
    this.request?.unsubscribe();
  }

  /** The part of the page to show. */
  get screen(): 'unavailable' | 'no-network' | 'code' | 'wait' | 'account' | 'verify' {
    const state = this.state!;
    if (!state.available) return 'unavailable';
    if (state.mode === 'verifying' && state.reason === 'confirm' && state.code) return 'code';
    if (state.mode === 'verifying' || state.mode === 'releasing') return 'wait';
    if (!state.network) return 'no-network';
    return state.developer && this.question !== 'new-key' ? 'account' : 'verify';
  }

  get pill(): { text: string, look: 'good' | 'busy' | 'quiet' } {
    const state = this.state!;
    if (this.screen === 'code') return { text: `Waiting for you · ${this.minutes(this.left(state.seconds))}`, look: 'busy' };
    if (state.online) return { text: 'Connected', look: 'good' };
    if (state.mode === 'off') return { text: 'Off', look: 'quiet' };
    return state.reason === 'connecting' ? { text: 'Connecting …', look: 'busy' } : { text: 'Not connected', look: 'quiet' };
  }

  /** What the owner should know, or nothing. */
  get notice(): string {
    const state = this.state!;
    if (state.appWaits) return `The StarMiner app is waiting for this miner. ${state.developer ? 'Connect' : 'Verify'} the miner first, then add it in the app.`;
    if (state.poolsAsked && !state.poolsAllowed) return POOLS_ASKED;
    if (state.online) return '';
    if (!state.on && state.developer && GOODBYES.includes(state.result)) return NOT_GIVEN_UP;
    const text = NOTICES[state.result] ?? (state.mode === 'off' ? '' : NOTICES[state.reason] ?? '');
    const seconds = this.left(state.retry);
    if (!text || !seconds) return text;
    return `${text} The miner tries again in ${seconds < 90 ? `${seconds} s` : `${Math.round(seconds / 60)} min`}.`;
  }

  /** How much is left of a time that the miner has told us some seconds ago. */
  left(seconds: number): number {
    return Math.max(0, seconds - Math.floor((Date.now() - this.receivedAt) / 1000));
  }

  press(action: CloudAction): void {
    this.question = undefined;
    this.cloudService.press(action, { news: this.news, terms: this.promised ? TERMS : 0 }).subscribe({
      next: () => this.look(),
      error: (error: HttpErrorResponse) =>
        this.toastr.error(typeof error.error === 'string' ? error.error : 'The miner does not answer.')
    });
  }

  /**
   * The switch "the app may change my pools". It moves at once, and a second later the page shows what the
   * miner has made of it.
   */
  allowPools(allowed: boolean): void {
    this.request?.unsubscribe(); // an answer that is on its way does not know about this yet
    this.state = { ...this.state!, poolsAllowed: allowed };
    this.nextLook = Date.now() + 10000;
    this.cloudService.press(allowed ? 'allow-pools' : 'lock-pools').subscribe({
      next: () => this.nextLook = Date.now() + 1000,
      error: () => {
        this.toastr.error('The miner has not heard that. Please try again.');
        this.look();
      }
    });
  }

  copyAndOpen(): void {
    const { code, link } = this.state!;
    if (this.copy(code)) this.toastr.success('The code is copied.');
    // The miner only shows links to places that it knows. A page still should not trust an address
    // that somebody else has given it, whoever that is.
    if (link.startsWith('https://')) window.open(link, '_blank', 'noopener');
  }

  private look(): void {
    this.nextLook = Date.now() + 10000; // in case that there is no answer
    this.request?.unsubscribe();
    this.request = this.cloudService.getState().subscribe({
      next: state => {
        this.state = state;
        this.receivedAt = Date.now();
        this.reachable = true;
        const waiting = state.mode !== 'off' && !state.online;
        this.nextLook = this.receivedAt + (waiting ? 2000 : 5000);
      },
      error: () => {
        this.reachable = false;
        this.nextLook = Date.now() + 5000;
      }
    });
  }

  private minutes(seconds: number): string {
    return `${Math.floor(seconds / 60)}:${String(seconds % 60).padStart(2, '0')}`;
  }

  /** The new way to copy a text only works on pages with https, and the miner has none. */
  private copy(text: string): boolean {
    const box = document.createElement('textarea');
    box.value = text;
    box.style.position = 'fixed';
    box.style.opacity = '0';
    document.body.appendChild(box);
    box.select();
    const done = document.execCommand('copy');
    box.remove();
    return done;
  }
}
