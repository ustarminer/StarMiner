/*
 * Tests of the page "Cloud", with a miner that only exists in this file.
 *
 * Part of the StarMiner firmware, a modified version of ESP-Miner
 * (https://github.com/bitaxeorg/ESP-Miner).
 *
 * Copyright (C) 2026 StarMiner, https://github.com/ustarminer
 * Written by SatSmith, https://github.com/satsmith
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

import { ComponentFixture, fakeAsync, TestBed, tick } from '@angular/core/testing';
import { provideNoopAnimations } from '@angular/platform-browser/animations';
import { Observable, of, switchMap, throwError, timer } from 'rxjs';
import { AppModule } from 'src/app/app.module';
import { CloudService } from 'src/app/services/cloud.service';
import { ICloudState } from 'src/models/ICloudState';

import { CloudComponent } from './cloud.component';

describe('CloudComponent', () => {
  const nothing: ICloudState = {
    available: true, network: true, mode: 'off', on: false, online: false, developer: '', reason: '', result: '',
    appWaits: false, poolsAllowed: false, poolsAsked: false, unsaved: false, link: '', code: '', seconds: 0, retry: 0, serialNumber: 'EXAMPLE-601A-0042', inApp: false
  };
  const verified: Partial<ICloudState> = { developer: 'octo-miner', on: true, mode: 'working' };
  const code: Partial<ICloudState> = {
    mode: 'verifying', reason: 'confirm', link: 'https://github.com/login/device', code: 'WDJB-MJHT', seconds: 899
  };

  /** Every state of the miner that has a look of its own: the state, a piece of the text, the buttons. */
  const looks: Record<string, [Partial<ICloudState>, string, string[]]> = {
    'a build without a cloud': [{ available: false }, 'without the address of a cloud', []],
    'no Wi-Fi': [{ network: false }, 'not connected to your Wi-Fi', []],
    'never verified': [{}, 'What the cloud gets', ['Read the terms of use', 'Verify with GitHub']],
    'the app was faster': [{ appWaits: true }, 'Verify the miner first', ['Read the terms of use', 'Verify with GitHub']],
    'the app was faster, and the cloud is off': [{ ...verified, on: false, mode: 'off', appWaits: true }, 'Connect the miner first',
      ['Connect', 'Make a new key', 'Give up this miner (before you sell it)']],
    'waiting for a code': [{ mode: 'verifying', reason: 'connecting' }, 'asking the cloud for a code', ['Cancel']],
    'the code': [code, 'WDJB-MJHT', ['Copy the code and open GitHub', 'Cancel']],
    'online': [{ ...verified, online: true }, 'open the StarMiner app in the same Wi-Fi and add this miner',
      ['Disconnect', 'Make a new key', 'Give up this miner (before you sell it)']],
    'online and in the app': [{ ...verified, online: true, inApp: true }, 'app can reach this miner',
      ['Disconnect', 'Make a new key', 'Give up this miner (before you sell it)']],
    'the app wanted to change the pools': [{ ...verified, online: true, inApp: true, poolsAsked: true }, 'Then allow it below, and try again in the app',
      ['Disconnect', 'Make a new key', 'Give up this miner (before you sell it)']],
    'the last change is not stored': [{ ...verified, online: true, inApp: true, unsaved: true }, 'could not store the last change yet',
      ['Disconnect', 'Make a new key', 'Give up this miner (before you sell it)']],
    'switched off': [{ ...verified, on: false, mode: 'off' }, 'octo-miner',
      ['Connect', 'Make a new key', 'Give up this miner (before you sell it)']],
    'no answer from the cloud': [{ ...verified, reason: 'service-not-reachable', retry: 74 }, 'tries again in 74 s',
      ['Try now', 'Disconnect', 'Make a new key', 'Give up this miner (before you sell it)']],
    'the key is used elsewhere': [{ ...verified, reason: 'elsewhere', result: 'elsewhere', retry: 2400 }, 'tries again in 40 min',
      ['Try now', 'Disconnect', 'Make a new key', 'Give up this miner (before you sell it)']],
    'the cloud does not know the key': [{ ...verified, reason: 'verify', result: 'verify', retry: 12600 }, 'Please verify it again. The miner tries again in 210 min',
      ['Try now', 'Disconnect', 'Make a new key', 'Give up this miner (before you sell it)']],
    'saying goodbye': [{ ...verified, mode: 'releasing', reason: 'connecting' }, 'saying goodbye', ['Cancel']],
    'not given up yet': [{ ...verified, on: false, mode: 'off', result: 'service-not-reachable' }, 'has not forgotten it yet',
      ['Connect', 'Make a new key', 'Give up this miner (before you sell it)']],
    'given up': [{ result: 'released' }, 'its next owner can verify it', ['Read the terms of use', 'Verify with GitHub']],
    'somebody else has it': [{ result: 'taken' }, 'Another account has already verified this miner', ['Read the terms of use', 'Verify with GitHub']]
  };

  let fixture: ComponentFixture<CloudComponent>;
  let answer: () => Observable<ICloudState>;
  let look: jasmine.Spy;
  let press: jasmine.Spy;

  const page = (): HTMLElement => fixture.nativeElement;
  const text = () => page().textContent!.replace(/\s+/g, ' ');
  const buttons = () => Array.from(page().querySelectorAll('button'));

  function click(label: string): void {
    buttons().find(button => button.textContent!.trim() === label)!.click();
    fixture.detectChanges();
    tick(1);
    fixture.detectChanges();
  }

  /** The miner says this from now on, and the page is open. */
  function open(state: Partial<ICloudState>): void {
    answer = () => of({ ...nothing, ...state });
    fixture = TestBed.createComponent(CloudComponent);
    fixture.detectChanges();
    tick(1);
    fixture.detectChanges();
    tick();
  }

  beforeEach(async () => {
    await TestBed.configureTestingModule({ imports: [AppModule], providers: [provideNoopAnimations()] }).compileComponents();
    const service = TestBed.inject(CloudService);
    look = spyOn(service, 'getState').and.callFake(() => answer());
    press = spyOn(service, 'press').and.returnValue(of({ success: true }));
  });

  for (const [name, [state, piece, labels]] of Object.entries(looks)) {
    it(`has the right text and buttons: ${name}`, fakeAsync(() => {
      open(state);
      expect(text()).toContain(piece);
      expect(buttons().map(button => button.textContent!.trim())).toEqual(labels);
      fixture.destroy();
    }));
  }

  it('has a text for every last word of the cloud', fakeAsync(() => {
    for (const result of ['verify', 'declined', 'expired', 'no-email', 'taken', 'limit', 'blocked', 'refused', 'released', 'other']) {
      open({ result });
      expect(page().querySelector('.notice')?.textContent?.length).withContext(result).toBeGreaterThan(20);
      fixture.destroy();
    }
  }));

  // Whoever sells a miner has to know that the cloud still has it in the list.
  it('says so when a miner could not be given up', fakeAsync(() => {
    for (const result of ['service-not-reachable', 'try-later', 'refused', 'blocked', 'elsewhere', 'other']) {
      open({ ...verified, on: false, mode: 'off', result });
      expect(text()).withContext(result).toContain('has not forgotten it yet');
      fixture.destroy();
    }
    for (const state of [{ ...verified, on: false, mode: 'off' as const }, { ...verified, result: 'blocked' }, { result: 'released' }]) {
      open(state);
      expect(text()).not.toContain('has not forgotten it yet');
      fixture.destroy();
    }
  }));

  // The style of the web interface paints every button in the main colour that is not marked as a
  // secondary one. An outlined button without this mark is red on red.
  it('has no button whose label cannot be read', fakeAsync(() => {
    for (const name of ['--button-bg', '--primary-color']) document.documentElement.style.setProperty(name, '#F80421');
    for (const [name, [state]] of Object.entries(looks)) {
      open(state);
      for (const button of buttons()) {
        const { color, backgroundColor } = getComputedStyle(button);
        expect(color).withContext(`${name}: ${button.textContent}`).not.toBe(backgroundColor);
      }
      fixture.destroy();
    }
    for (const name of ['--button-bg', '--primary-color']) document.documentElement.style.removeProperty(name);
  }));

  it('says what the cloud gets before somebody verifies the miner', fakeAsync(() => {
    open({});
    for (const piece of ['GitHub name', 'e-mail address', 'serial number', 'settings, pools and its addresses in your network', 'No passwords', 'internet address', 'one year']) {
      expect(text()).toContain(piece);
    }
    fixture.destroy();
  }));

  it('says who can do what, next to the buttons that matter', fakeAsync(() => {
    for (const state of [{}, { ...verified, online: true }]) {
      open(state);
      for (const piece of ['Open to inspection', 'signs every order', 'has no key', 'checks the signature', 'There is no fee', 'nobody can change the pool through the cloud unless you allow it', 'off until you switch it on']) {
        expect(text()).toContain(piece);
      }
      const link = page().querySelector<HTMLAnchorElement>('a[target=_blank]')!;
      expect(link.href).toBe('https://github.com/ustarminer/StarMiner');
      expect(link.rel).toBe('noopener');
      fixture.destroy();
    }
    open(code); // here, only the code matters
    expect(text()).not.toContain('Open to inspection');
    fixture.destroy();
  }));

  it('lets the app change the pools only when somebody has switched that on', fakeAsync(() => {
    const box = () => page().querySelector<HTMLInputElement>('#pools')!;
    const flip = () => {
      box().click();
      fixture.detectChanges();
      tick(1);
      fixture.detectChanges();
    };
    // It is next to the button that switches the cloud on, and it is still there afterwards. In both places it is off.
    for (const state of [{}, { ...verified, online: true }, { ...verified, on: false, mode: 'off' as const }]) {
      press.calls.reset();
      open(state);
      expect(text()).toContain('The app may also change my pools and wallet address');
      expect(box().checked).toBeFalse();
      flip();
      expect(press.calls.allArgs()).toEqual([['allow-pools']]);
      expect(box().checked).withContext('it moves at once').toBeTrue();
      answer = () => of({ ...nothing, ...state, poolsAllowed: true });
      tick(2000);
      fixture.detectChanges();
      expect(box().checked).withContext('and the miner agrees').toBeTrue();
      flip();
      expect(press.calls.mostRecent().args).toEqual(['lock-pools']);
      expect(box().checked).toBeFalse();
      fixture.destroy();
    }
  }));

  it('shows where the switch really is when the miner has not heard it', fakeAsync(() => {
    open({ ...verified, online: true });
    press.and.returnValue(timer(100).pipe(switchMap(() => throwError(() => new Error('no answer')))));
    page().querySelector<HTMLInputElement>('#pools')!.click();
    for (const wait of [1, 100, 1]) {
      fixture.detectChanges();
      tick(wait);
    }
    fixture.detectChanges();
    tick(1);
    expect(page().querySelector<HTMLInputElement>('#pools')!.checked).toBeFalse();
    fixture.destroy();
    tick(10000); // the message goes away
  }));

  it('keeps the question about a new key open while somebody moves the switch', fakeAsync(() => {
    open({ ...verified, online: true });
    click('Make a new key');
    page().querySelector<HTMLInputElement>('#pools')!.click();
    fixture.detectChanges();
    expect(text()).toContain('The old one stops working at once');
    fixture.destroy();
  }));

  it('sends no news unless somebody has asked for them', fakeAsync(() => {
    open({});
    page().querySelector<HTMLInputElement>('#promise')!.click();
    fixture.detectChanges();
    click('Verify with GitHub');
    expect(press).toHaveBeenCalledOnceWith('verify', { news: false, terms: 1 });
    page().querySelector<HTMLInputElement>('#news')!.click();
    fixture.detectChanges();
    click('Verify with GitHub');
    expect(press.calls.mostRecent().args).toEqual(['verify', { news: true, terms: 1 }]);
    fixture.destroy();
  }));

  // The service is for genuine miners, and whoever verifies one has promised that before.
  it('does nothing before the owner has accepted the terms of use', fakeAsync(() => {
    open({});
    const button = () => buttons().find(one => one.textContent!.includes('Verify with GitHub')) as HTMLButtonElement;
    expect(button().disabled).toBeTrue();
    button().click();
    expect(press).not.toHaveBeenCalled();
    expect(text()).not.toContain('What you should know');
    click('Read the terms of use');
    expect(text()).toContain('at your own risk');
    expect(button().disabled).toBeTrue(); // to read them is not to accept them
    const tick = page().querySelector<HTMLInputElement>('#promise')!;
    tick.click();
    fixture.detectChanges();
    expect(button().disabled).toBeFalse();
    tick.click();
    fixture.detectChanges();
    expect(button().disabled).toBeTrue();
    fixture.destroy();
  }));

  it('opens the page of GitHub, and no address of another kind', fakeAsync(() => {
    const go = spyOn(window, 'open');
    open(code);
    click('Copy the code and open GitHub');
    expect(go).toHaveBeenCalledOnceWith('https://github.com/login/device', '_blank', 'noopener');
    fixture.destroy();

    go.calls.reset();
    for (const link of ['javascript:alert(1)', 'http://github.com/login/device', 'data:text/html,hello', '']) {
      open({ ...code, link });
      click('Copy the code and open GitHub');
      expect(go).withContext(link).not.toHaveBeenCalled();
      fixture.destroy();
    }
    tick(10000); // the message "The code is copied" goes away
  }));

  it('shows a text from the miner as a text', fakeAsync(() => {
    open({ ...verified, developer: '<img src=x onerror=alert(1)>', online: true });
    expect(page().querySelector('img')).toBeNull();
    expect(text()).toContain('<img src=x onerror=alert(1)>');
    fixture.destroy();
  }));

  it('asks once more before a miner is given up', fakeAsync(() => {
    open({ ...verified, online: true });
    click('Give up this miner (before you sell it)');
    expect(press).not.toHaveBeenCalled();
    click('Keep it');
    expect(press).not.toHaveBeenCalled();
    click('Give up this miner (before you sell it)');
    click('Yes, give it up');
    expect(press.calls.mostRecent().args[0]).toBe('release');
    fixture.destroy();
  }));

  it('explains what a new key means before it makes one', fakeAsync(() => {
    open({ ...verified, online: true });
    click('Make a new key');
    expect(press).not.toHaveBeenCalled();
    expect(text()).toContain('The old one stops working at once');
    expect(text()).toContain('What the cloud gets');
    click('Back');
    expect(text()).toContain('octo-miner');
    click('Make a new key');
    page().querySelector<HTMLInputElement>('#promise')!.click();
    fixture.detectChanges();
    click('Verify with GitHub');
    expect(press.calls.mostRecent().args[0]).toBe('verify');
    fixture.destroy();
  }));

  it('counts the time of the code down', fakeAsync(() => {
    open(code);
    expect(text()).toContain('14:59');
    answer = () => throwError(() => new Error('no answer'));
    tick(9000);
    fixture.detectChanges();
    expect(text()).toContain('14:50');
    expect(text()).toContain('The miner does not answer');
    fixture.destroy();
  }));

  it('asks the miner more often while something is going on', fakeAsync(() => {
    const looksInOneMinute = (state: Partial<ICloudState>) => {
      open(state);
      look.calls.reset();
      tick(60000);
      fixture.destroy();
      return look.calls.count();
    };
    expect(looksInOneMinute(code)).toBeGreaterThanOrEqual(20);
    expect(looksInOneMinute({ ...verified, online: true })).toBeLessThanOrEqual(12);
    look.calls.reset();
    tick(60000);
    expect(look).withContext('the page is closed').not.toHaveBeenCalled();
  }));
});
