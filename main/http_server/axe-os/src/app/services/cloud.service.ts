/*
 * Part of the StarMiner firmware, a modified version of ESP-Miner
 * (https://github.com/bitaxeorg/ESP-Miner).
 *
 * Copyright (C) 2026 StarMiner, https://github.com/ustarminer
 * Written by SatSmith, https://github.com/satsmith
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

import { HttpClient } from '@angular/common/http';
import { Injectable } from '@angular/core';
import { Observable, of, timeout } from 'rxjs';
import { CloudAction, ICloudState } from 'src/models/ICloudState';

import { environment } from '../../environments/environment';

@Injectable({
  providedIn: 'root'
})
export class CloudService {

  constructor(
    private httpClient: HttpClient
  ) { }

  public getState(): Observable<ICloudState> {
    if (environment.production) {
      return this.httpClient.get<ICloudState>('/api/system/cloud').pipe(timeout(5000));
    }

    // Mock data for development
    return of({
      available: true,
      network: true,
      mode: 'off',
      on: false,
      online: false,
      developer: '',
      reason: '',
      result: '',
      appWaits: false,
      poolsAllowed: false,
      poolsAsked: false,
      unsaved: false,
      link: '',
      code: '',
      seconds: 0,
      retry: 0,
      serialNumber: 'EXAMPLE-601A-0042',
      inApp: false
    });
  }

  /** Presses a button. What comes of it shows up in getState() a moment later. */
  public press(action: CloudAction, ticks = { news: false, terms: 0 }): Observable<{ success: boolean }> {
    if (environment.production) {
      const body = action === 'verify' ? { action, ...ticks } : { action };
      return this.httpClient.post<{ success: boolean }>('/api/system/cloud', body).pipe(timeout(5000));
    }
    return of({ success: true });
  }
}
