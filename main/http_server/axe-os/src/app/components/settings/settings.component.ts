import { translate } from 'src/app/language';
import { Component, ViewChild, AfterViewInit, OnInit, OnDestroy } from '@angular/core';
import { AsyncPipe, NgIf } from '@angular/common';
import { FormGroup } from '@angular/forms';
import { Observable, Subject, timer, of } from 'rxjs';
import { catchError, exhaustMap, takeUntil, timeout } from 'rxjs/operators';
import { EditComponent } from '../edit/edit.component';
import { HttpClient } from '@angular/common/http';

interface AutoTuneStatus {
  supported: boolean;
  busy: boolean;
  profile: string;
  phase: string;
  reason: string;
  frequency: number;
  voltage: number;
  stableFrequency: number;
  stableVoltage: number;
  seconds: number;
  window: number;
}

@Component({
  selector: 'app-settings',
  standalone: true,
  imports: [AsyncPipe, NgIf, EditComponent],
  templateUrl: './settings.component.html',
})
export class SettingsComponent implements AfterViewInit, OnInit, OnDestroy {
  readonly tr = translate;
  form$!: Observable<FormGroup | null>;
  @ViewChild(EditComponent) editComponent!: EditComponent;

  tune?: AutoTuneStatus;
  tuneError = '';
  sending = false;
  private destroy$ = new Subject<void>();

  constructor(private http: HttpClient) {}

  ngAfterViewInit() {
    this.form$ = this.editComponent.form$;
  }

  ngOnInit() {
    timer(0, 3000).pipe(
      exhaustMap(() => this.http.get<{autoTune?: AutoTuneStatus}>('/api/system/info').pipe(
        timeout(8000),
        catchError(() => of(null))
      )),
      takeUntil(this.destroy$)
    ).subscribe(info => {
      this.tune = info?.autoTune;
    });
  }

  command(profile: string) {
    if (this.sending) return;
    this.sending = true;
    this.tuneError = '';
    this.http.patch('/api/system', { autoTune: profile }, { responseType: 'text' })
      .pipe(timeout(8000), takeUntil(this.destroy$))
      .subscribe({
        next: () => { this.sending = false; },
        error: () => {
          this.sending = false;
          this.tuneError = 'Command rejected. Check mining status and stop AutoTune before changing profiles.';
        }
      });
  }

  ngOnDestroy() {
    this.destroy$.next();
    this.destroy$.complete();
  }
}
