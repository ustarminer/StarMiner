import { TestBed } from '@angular/core/testing';
import { provideHttpClient } from '@angular/common/http';
import { provideHttpClientTesting, HttpTestingController } from '@angular/common/http/testing';
import { OperationsComponent } from './operations.component';

describe('Operations', () => {
  let page: OperationsComponent;
  let http: HttpTestingController;
  const settings = {quiet:1,schedule:1,start:1320,end:420,sleep:0,page:1,cap:21,watchdog:1,efficient:1};

  beforeEach(() => {
    TestBed.configureTestingModule({
      imports:[OperationsComponent],
      providers:[provideHttpClient(),provideHttpClientTesting()]
    });
    page = TestBed.createComponent(OperationsComponent).componentInstance;
    http = TestBed.inject(HttpTestingController);
  });

  afterEach(() => http.verify());

  it('only stages safe imported settings and preserves the lock', async () => {
    page.cfg={lock:1};
    const restore = async (cap:number) => {
      const file = new File([JSON.stringify({format:'starminer-ops-v1',settings:{...settings,lock:0,cap,stratumUser:'invalid'}})],'test.json');
      await page.restore({files:[file],value:'test.json'} as unknown as HTMLInputElement);
    };
    await restore(28);
    expect(page.dirty).toBe(false);
    await restore(22);
    expect(page.cfg).toEqual({...settings,cap:22,lock:1});
    expect(page.dirty).toBe(true);
    expect(page.time('start')).toBe('22:00');
  });

  it('preserves edits while polling a device', async () => {
    page.dirty=true;
    page.cfg={cap:18};
    const reading=page.refresh();
    http.expectOne('/api/system/controls').flush({settings});
    http.expectOne('/api/system/info').flush({hashRate_1h:1200,networkDifficulty:1e14});
    await reading;
    expect(page.cfg['cap']).toBe(18);
    expect(page.odds || 0).toBeGreaterThan(0);
  });
});
