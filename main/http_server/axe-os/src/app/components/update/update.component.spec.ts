/*
 * Tests of the page "Update". No file leaves the browser here, the service that sends them is replaced.
 *
 * Part of the StarMiner firmware, a modified version of ESP-Miner
 * (https://github.com/bitaxeorg/ESP-Miner).
 *
 * Copyright (C) 2026 StarMiner, https://github.com/ustarminer
 * Written by SatSmith, https://github.com/satsmith
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */

import { HttpResponse } from '@angular/common/http';
import { ComponentFixture, discardPeriodicTasks, fakeAsync, flush, TestBed, tick } from '@angular/core/testing';
import { provideNoopAnimations } from '@angular/platform-browser/animations';
import { NEVER, of, throwError } from 'rxjs';
import { AppModule } from 'src/app/app.module';
import { SystemService } from 'src/app/services/system.service';

import { UpdateComponent } from './update.component';

describe('UpdateComponent', () => {
  let fixture: ComponentFixture<UpdateComponent>;
  let send: Record<'firmware' | 'website', jasmine.Spy>;
  let info: jasmine.Spy;

  const page = (): HTMLElement => fixture.nativeElement;
  const text = () => page().textContent!.replace(/\s+/g, ' ');
  const buttons = (label: string) => Array.from(page().querySelectorAll('button')).filter(button => button.textContent!.trim() === label);
  const inputs = () => Array.from(page().querySelectorAll<HTMLInputElement>('input[type=file]'));

  /** Somebody picks a file. The first field is for www.bin and the second one for esp-miner.bin. */
  function pick(field: number, name: string): File {
    const data = new DataTransfer();
    const file = new File(['the content does not matter here'], name);
    data.items.add(file);
    inputs()[field].files = data.files;
    inputs()[field].dispatchEvent(new Event('change'));
    fixture.detectChanges();
    return file;
  }

  function press(label: string): void {
    buttons(label)[0].click();
    fixture.detectChanges();
  }

  beforeEach(async () => {
    await TestBed.configureTestingModule({ imports: [AppModule], providers: [provideNoopAnimations()] }).compileComponents();
    const service = TestBed.inject(SystemService);
    send = {
      firmware: spyOn(service, 'performOTAUpdate').and.returnValue(NEVER),
      website: spyOn(service, 'performWWWOTAUpdate').and.returnValue(NEVER)
    };
    info = spyOn(service, 'getInfo').and.returnValue(NEVER);
    fixture = TestBed.createComponent(UpdateComponent);
    fixture.detectChanges();
  });

  it('is open for everybody at home', () => {
    const browse = buttons('Browse');
    expect(browse.length).toBe(2);
    for (const [n, button] of browse.entries()) {
      expect(button.disabled).toBeFalse();
      const choose = spyOn(inputs()[n], 'click');
      button.click();
      expect(choose).toHaveBeenCalledTimes(1);
    }
    for (const element of Array.from(page().querySelectorAll('*'))) {
      expect(getComputedStyle(element).position).withContext(element.className).not.toBe('fixed'); // nothing covers the page
    }
  });

  it('says which files belong here, and how to go back', () => {
    for (const piece of ['your own build', 'StarMiner 601 and 601a', 'other voltage settings', 'save the whole flash memory']) {
      expect(text()).toContain(piece);
    }
    const link = page().querySelector<HTMLAnchorElement>('a[target=_blank]')!;
    expect(link.href).toBe('https://github.com/ustarminer/StarMiner');
    expect(link.rel).toBe('noopener');
  });

  it('takes no file with another name', () => {
    for (const [field, name] of [[0, 'esp-miner.bin'], [1, 'www.bin'], [1, 'esp-miner(1).bin'], [0, 'backup.bin']] as [number, string][]) {
      pick(field, name);
      expect(buttons('Start').length).withContext(name).toBe(0);
    }
    expect(send.firmware).not.toHaveBeenCalled();
    expect(send.website).not.toHaveBeenCalled();
  });

  for (const [field, name, target, other] of [[0, 'www.bin', 'website', 'firmware'], [1, 'esp-miner.bin', 'firmware', 'website']] as const) {
    it(`asks before it installs ${name}`, () => {
      pick(field, name);
      expect(text()).toContain(`${name} will be installed now`);
      press('Cancel');
      expect(buttons('Start').length).toBe(0);
      expect(send[target]).not.toHaveBeenCalled();

      const file = pick(field, name);
      press('Start');
      expect(send[target]).toHaveBeenCalledOnceWith(file);
      expect(send[other]).not.toHaveBeenCalled();
    });
  }

  for (const [field, name, target] of [[0, 'www.bin', 'website'], [1, 'esp-miner.bin', 'firmware']] as const) {
    it(`reloads after ${name}, when the miner is back`, fakeAsync(() => {
      const reload = spyOn(fixture.componentInstance, 'reload');
      send[target].and.returnValue(of(new HttpResponse({ status: 200 })));
      pick(field, name);
      press('Start');
      info.and.returnValue(throwError(() => new Error('nobody is there')));
      tick(11000);
      expect(reload).not.toHaveBeenCalled(); // it is still starting
      info.and.returnValue(of({ version: 'V1.0.1' }));
      tick(2000);
      expect(reload).toHaveBeenCalledTimes(1);
      tick(20000);
      expect(reload).toHaveBeenCalledTimes(1);
      flush();
      discardPeriodicTasks();
    }));
  }

  it('installs one file at a time', () => {
    pick(1, 'esp-miner.bin');
    press('Start');
    for (const button of buttons('Browse')) expect(button.disabled).toBeTrue();
    pick(0, 'www.bin');
    expect(buttons('Start').length).toBe(0);
    expect(send.website).not.toHaveBeenCalled();
  });

  it('can be left while nothing is on its way, and asks when something is', fakeAsync(() => {
    const leave = () => {
      const event = new Event('beforeunload', { cancelable: true });
      fixture.componentInstance.preventRefreshDuringUpgrade(event);
      return event.defaultPrevented;
    };
    expect(leave()).toBeFalse();
    pick(1, 'esp-miner.bin');
    press('Start');
    tick();
    expect(leave()).toBeTrue();
  }));
});
