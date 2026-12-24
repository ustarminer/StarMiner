import { Component, HostListener, ViewChild } from '@angular/core';
import { catchError, distinctUntilChanged, EMPTY, exhaustMap, finalize, Observable, shareReplay, switchMap, take, timeout, timer } from 'rxjs';
import { HttpErrorResponse, HttpEventType } from '@angular/common/http';
import { ToastrService } from 'ngx-toastr';
import { LoadingService } from 'src/app/services/loading.service';
import { SystemService } from 'src/app/services/system.service';
import { ModalComponent } from '../modal/modal.component';

type UpgradeTarget = 'firmware' | 'website';

@Component({
  selector: 'app-update',
  templateUrl: './update.component.html',
  styleUrls: ['./update.component.scss']
})
export class UpdateComponent {

  public firmwareUpdateProgress: number | null = null;
  public websiteUpdateProgress: number | null = null;

  public info$: Observable<any>;

  public pendingUpgradeType: UpgradeTarget | null = null;
  public pendingUpgradeFile: File | null = null;
  public upgradeInProgress = false;

  @ViewChild('confirmUpgradeModal') confirmUpgradeModal!: ModalComponent;

  constructor(
    private systemService: SystemService,
    private toastrService: ToastrService,
    private loadingService: LoadingService,
  ) {
    this.info$ = timer(0, 5000).pipe(
      switchMap(() => this.systemService.getInfo()),
      distinctUntilChanged((prev, curr) => JSON.stringify(prev) === JSON.stringify(curr)),
      shareReplay({ refCount: true, bufferSize: 1 })
    );
  }

  private otaUpdate(file: File) {
    this.upgradeInProgress = true;
    this.systemService.performOTAUpdate(file)
      .pipe(
        this.loadingService.lockUIUntilComplete(),
        finalize(() => {
          this.firmwareUpdateProgress = null;
          this.upgradeInProgress = false;
        })
      )
      .subscribe({
        next: (event) => {
          if (event.type === HttpEventType.UploadProgress) {
            this.firmwareUpdateProgress = Math.round((event.loaded / (event.total as number)) * 100);
          } else if (event.type === HttpEventType.Response) {
            if (event.ok) {
              this.toastrService.success('Firmware updated. This page will reload when the miner is back.');
              this.reloadWhenBack();
            } else {
              this.toastrService.error(event.statusText);
            }
          }
          else if (event instanceof HttpErrorResponse)
          {
            this.toastrService.error(event.error);
          }
        },
        error: (err) => {
          this.toastrService.error(err.error);
        }
      });
  }

  private otaWWWUpdate(file: File) {
    this.upgradeInProgress = true;
    this.systemService.performWWWOTAUpdate(file)
      .pipe(
        this.loadingService.lockUIUntilComplete(),
        finalize(() => {
          this.websiteUpdateProgress = null;
          this.upgradeInProgress = false;
        })
      ).subscribe({
        next: (event) => {
          if (event.type === HttpEventType.UploadProgress) {
            this.websiteUpdateProgress = Math.round((event.loaded / (event.total as number)) * 100);
          } else if (event.type === HttpEventType.Response) {
            if (event.ok) {
              this.toastrService.success('AxeOS updated. This page will reload when the miner is back.');
              this.reloadWhenBack();
            } else {
              this.toastrService.error(event.statusText);
            }
          }
          else if (event instanceof HttpErrorResponse)
          {
            const errorMessage = event.error?.message || event.message || 'Unknown error occurred';
            this.toastrService.error(errorMessage);
          }
        },
        error: (err) => {
          const errorMessage = err.error?.message || err.message || 'Unknown error occurred';
          this.toastrService.error(errorMessage);
        }
      });
  }

  /** After both kinds of update the miner restarts, one second after its answer. So wait a little, and then ask until it is there again. */
  private reloadWhenBack(): void {
    timer(4000, 2000).pipe(
      exhaustMap(() => this.systemService.getInfo().pipe(timeout(5000), catchError(() => EMPTY))),
      take(1)
    ).subscribe(() => this.reload());
  }

  /** A method of its own, so that a test can watch it. */
  public reload(): void {
    window.location.reload();
  }

  public onFileSelected(type: UpgradeTarget, event: Event): void {
    if (this.upgradeInProgress) {
      return;
    }

    const input = event.target as HTMLInputElement;
    const file = input.files && input.files.length > 0 ? input.files[0] : null;
    input.value = '';

    if (!file) {
      this.pendingUpgradeType = null;
      return;
    }

    const expectedName = type === 'firmware' ? 'esp-miner.bin' : 'www.bin';
    if (file.name != expectedName) {
      this.toastrService.error(`Incorrect file, looking for ${expectedName}.`);
      this.pendingUpgradeType = null;
      return;
    }

    this.pendingUpgradeType = type;
    this.pendingUpgradeFile = file;
    this.confirmUpgradeModal.isVisible = true;
  }

  public confirmUpgrade(): void {
    if (this.upgradeInProgress) {
      return;
    }

    const type = this.pendingUpgradeType;
    const file = this.pendingUpgradeFile;

    this.confirmUpgradeModal.isVisible = false;
    this.pendingUpgradeType = null;
    this.pendingUpgradeFile = null;

    if (!type || !file) {
      return;
    }

    if (type === 'firmware') {
      this.otaUpdate(file);
    } else {
      this.otaWWWUpdate(file);
    }
  }

  public cancelUpgrade(): void {
    this.pendingUpgradeType = null;
    this.pendingUpgradeFile = null;
    this.confirmUpgradeModal.isVisible = false;
  }

  @HostListener('window:beforeunload', ['$event'])
  public preventRefreshDuringUpgrade(event: BeforeUnloadEvent): void {
    if (!this.upgradeInProgress) {
      return;
    }

    event.preventDefault();
    event.returnValue = '';
  }
}
