import { translate } from 'src/app/language';
import { Component, ViewChild, ElementRef, DestroyRef, inject, OnInit } from '@angular/core';
import { Observable, switchMap, catchError, of, EMPTY, defer, expand, retry, timer } from 'rxjs';
import { takeUntilDestroyed } from '@angular/core/rxjs-interop';
import { HttpErrorResponse, HttpEventType } from '@angular/common/http';
import { getHttpErrorMessage } from 'src/app/utils/error-handler';
import { ToastrService } from 'ngx-toastr';
import { GithubRelease, GithubUpdateService } from 'src/app/services/github-update.service';
import { SystemApiService } from 'src/app/services/system.service';
import { LiveDataService } from 'src/app/services/live-data.service';
import { LocalStorageService } from 'src/app/local-storage.service';
import { ModalComponent } from '../modal/modal.component';
import { FirmwareChecksum, FirmwarePullStatus, SystemInfo } from 'src/app/generated/models';
import { AsyncPipe } from '@angular/common';
import { CheckboxComponent } from '../checkbox/checkbox.component';
import { FormsModule } from '@angular/forms';

import { ProgressbarComponent } from '../progressbar/progressbar.component';

const IGNORE_RELEASE_CHECK_WARNING = 'IGNORE_RELEASE_CHECK_WARNING';

export type FirmwareVerifyStatus = 'idle' | 'checking' | 'match' | 'mismatch' | 'no-release' | 'no-digest' | 'error';

const stableTag = /^v(0|[1-9][0-9]{0,5})\.(0|[1-9][0-9]{0,5})\.(0|[1-9][0-9]{0,5})$/;

@Component({
  selector: 'app-update',
  templateUrl: './update.component.html',
  styleUrls: ['./update.component.scss'],
  imports: [ModalComponent, CheckboxComponent, ProgressbarComponent, FormsModule, AsyncPipe]
})
export class UpdateComponent implements OnInit {
  readonly tr = translate;
  private readonly destroyRef = inject(DestroyRef);

  public firmwareUpdateProgress: number = 0;
  public websiteUpdateProgress: number = 0;

  public checking = false;
  public releaseError = '';
  public latestRelease: GithubRelease | null = null;
  public pulling = false;

  get firmwareAsset() {
    return this.latestRelease?.assets?.find(asset => asset.name === 'esp-miner.bin');
  }

  public info$: Observable<SystemInfo>;

  @ViewChild('firmwareUpload') firmwareUpload!: ElementRef<HTMLInputElement>;
  @ViewChild('websiteUpload') websiteUpload!: ElementRef<HTMLInputElement>;

  @ViewChild('privacyModal') privacyModal?: ModalComponent;
  @ViewChild('progressModal') progressModal?: ModalComponent;

  public updateTarget: string = '';
  public updateStatus: 'progress' | 'success' | 'error' = 'progress';
  public updateMessage: string = '';

  public verifyStatus: FirmwareVerifyStatus = 'idle';
  public deviceChecksum: FirmwareChecksum | null = null;
  public releaseChecksum: string | null = null;
  public verifyReleaseUrl: string | null = null;

  private currentVersion: string | undefined = undefined;
  private pendingGithubAction: (() => void) | null = null;

  constructor(
    private systemService: SystemApiService,
    private liveDataService: LiveDataService,
    private toastrService: ToastrService,
    private githubUpdateService: GithubUpdateService,
    private localStorageService: LocalStorageService,
  ) {
    this.info$ = this.liveDataService.info$;

    // Reload page if firmware version changes
    this.liveDataService.info$.pipe(takeUntilDestroyed(this.destroyRef)).subscribe(info => {
      if (this.currentVersion === undefined) {
        this.currentVersion = info.version;
      } else if (info.version !== this.currentVersion) {
        window.location.reload();
      }
    });

    // Reload page when device comes back online after a successful update
    this.liveDataService.connected$.pipe(takeUntilDestroyed(this.destroyRef)).subscribe(connected => {
      if (connected && this.updateStatus === 'success') {
        window.location.reload();
      }
    });
  }

  onFileSelected(event: Event, target: 'websiteUpload' | 'firmwareUpload') {
    const input = event.target as HTMLInputElement;
    if (input.files && input.files.length > 0) {
      const file = input.files[0];
      if (target === 'websiteUpload') {
        this.otaWWWUpdate(file);
      } else {
        this.otaUpdate(file);
      }
    }
  }

  otaUpdate(file: File) {
    if (this.firmwareUpload) {
      this.firmwareUpload.nativeElement.value = '';
    }

    if (file.name != 'esp-miner.bin') {
      this.toastrService.error('Incorrect file, looking for esp-miner.bin.');
      return;
    }

    this.updateTarget = 'Firmware';
    this.updateStatus = 'progress';
    this.updateMessage = '';
    if (this.progressModal) {
      this.progressModal.isVisible = true;
    }

    this.systemService.performOTAUpdate(file)
      .subscribe({
        next: (event: any) => {
          if (event.type === HttpEventType.UploadProgress) {
            this.firmwareUpdateProgress = Math.round((event.loaded / (event.total as number)) * 100);
          } else if (event.type === HttpEventType.Response) {
            if (event.ok) {
              this.updateStatus = 'success';
              this.updateMessage = 'Firmware updated. The page will reload when the device comes back online.';
            } else {
              this.updateStatus = 'error';
              this.updateMessage = event.statusText || 'An unknown error occurred.';
            }
          }
          else if (event instanceof HttpErrorResponse)
          {
            this.updateStatus = 'error';
            this.updateMessage = getHttpErrorMessage(event);
          }
        },
        error: (err) => {
          this.updateStatus = 'error';
          this.updateMessage = getHttpErrorMessage(err);
        },
        complete: () => {
          this.firmwareUpdateProgress = 0;
        }
      });
  }

  otaWWWUpdate(file: File) {
    if (this.websiteUpload) {
      this.websiteUpload.nativeElement.value = '';
    }

    if (file.name != 'www.bin') {
      this.toastrService.error('Incorrect file, looking for www.bin.');
      return;
    }

    this.updateTarget = 'AxeOS';
    this.updateStatus = 'progress';
    this.updateMessage = '';
    if (this.progressModal) {
      this.progressModal.isVisible = true;
    }

    this.systemService.performWWWOTAUpdate(file)
      .subscribe({
        next: (event: any) => {
          if (event.type === HttpEventType.UploadProgress) {
            this.websiteUpdateProgress = Math.round((event.loaded / (event.total as number)) * 100);
          } else if (event.type === HttpEventType.Response) {
            if (event.ok) {
              this.updateStatus = 'success';
              this.updateMessage = 'AxeOS updated. The page will reload when the device comes back online.';
            } else {
              this.updateStatus = 'error';
              this.updateMessage = event.statusText || 'An unknown error occurred.';
            }
          }
          else if (event instanceof HttpErrorResponse)
          {
            this.updateStatus = 'error';
            this.updateMessage = getHttpErrorMessage(event);
          }
        },
        error: (err) => {
          this.updateStatus = 'error';
          this.updateMessage = getHttpErrorMessage(err);
        },
        complete: () => {
          this.websiteUpdateProgress = 0;
        }
      });
  }

  // https://gist.github.com/elfefe/ef08e583e276e7617cd316ba2382fc40
  public simpleMarkdownParser(markdown: string): string {
    const toHTML = markdown
      .replace(/^#{1,6}\s+(.+)$/gim, '<h4 class="mt-2">$1</h4>') // Headlines
      .replace(/\*\*(.+?)\*\*|__(.+?)__/gim, '<b>$1</b>') // Bold text
      .replace(/\*(.+?)\*|_(.+?)_/gim, '<i>$1</i>') // Italic text
      .replace(/\[(.*?)\]\((.*?)\s?(?:"(.*?)")?\)/gm, '<a href="$2" class="underline text-white" target="_blank">$1</a>') // Markdown links
      .replace(/(https?:\/\/github\.com\/.+\/(.+[^\s])+)/gim, (match, p1, p2) => `<a href="${p1}" target="_blank">${match.includes('/pull/') ? '#' : ''}${p2}</a>`) // Regular links
      .replace(/@([^\s]+)/gim, ' <a href="https://github.com/$1" target="_blank">@$1</a> ') // Username links
      .replace(/^\s*[-+*]\s?(.+)$/gim, '<li>$1</li>') // Unordered list
      .replace(/`([^`]+)`/gim, '<code class="bg-surface-100 rounded px-1">$1</code>') // Code
      .replace(/\r\n\r\n/gim, '<br>'); // Breaks

    return toHTML.trim();
  }

  public handleReleaseCheck(): void {
    this.requestGithubAccess(() => {
      this.checking = true;
      this.releaseError = '';
      this.latestRelease = null;
      this.githubUpdateService.getLatestRelease().pipe(takeUntilDestroyed(this.destroyRef)).subscribe({
        next: release => {
          this.checking = false;
          this.latestRelease = release;
        },
        error: err => {
          this.checking = false;
          this.releaseError = err.status === 404 ? 'No stable release yet.' : 'Cannot reach GitHub. Try again later.';
        }
      });
    });
  }

  ngOnInit(): void {
    this.systemService.getFirmwarePull().pipe(takeUntilDestroyed(this.destroyRef)).subscribe({
      next: status => {
        if (!this.pulling && ['checking', 'downloading', 'verifying', 'rebooting'].includes(status.state)) {
          this.trackPull(of(status));
        }
      },
      error: () => {}
    });
  }

  public pullBlocked(info: SystemInfo): string {
    const release = this.latestRelease;
    if (info.boardVersion !== '601a' || info.nominalVoltage !== 12) return 'Requires StarMiner 601a (12 V).';
    if (!release || release.draft || release.prerelease || !stableTag.test(release.tag_name)) return 'No stable update available.';
    const current = stableTag.exec(info.version);
    if (current) {
      const next = stableTag.exec(release.tag_name)!;
      const diff = [1, 2, 3].map(i => Number(next[i]) - Number(current[i])).find(value => value !== 0);
      if (!diff || diff < 0) return 'Your firmware is up to date.';
    }
    if (!/^sha256:[a-f0-9]{64}$/.test(this.firmwareAsset?.digest ?? '')) return 'Waiting for the firmware and its SHA-256.';
    if (!info.useNTP) return 'Enable Time Sync in Network, save and restart before installing.';
    return '';
  }

  public installRelease(info: SystemInfo): void {
    const tag = this.latestRelease?.tag_name;
    const digest = this.firmwareAsset?.digest;
    if (this.pulling || !tag || !digest || this.pullBlocked(info)) return;
    if (!confirm('Install ' + tag + ' from maelremrem/StarMiner on this 601a (12 V)? The miner will download the firmware and restart. Keep power connected.')) return;
    this.trackPull(this.systemService.startFirmwarePull({ tag, digest }));
  }

  private trackPull(initial: Observable<FirmwarePullStatus>): void {
    this.pulling = true;
    this.updateTarget = 'Firmware from GitHub';
    this.updateStatus = 'progress';
    this.updateMessage = 'Checking release...';
    this.firmwareUpdateProgress = 0;
    if (this.progressModal) this.progressModal.isVisible = true;

    initial.pipe(
      expand(status => ['checking', 'downloading', 'verifying'].includes(status.state)
        ? timer(1000).pipe(switchMap(() => defer(() => this.systemService.getFirmwarePull()).pipe(
          retry({ count: 3, delay: 1500 })
        )))
        : EMPTY),
      takeUntilDestroyed(this.destroyRef)
    ).subscribe({
      next: status => {
        this.firmwareUpdateProgress = status.progress;
        this.updateMessage = status.message;
        if (status.state === 'rebooting') {
          this.updateStatus = 'success';
        } else if (status.state === 'error' || status.state === 'idle') {
          this.pulling = false;
          this.updateStatus = 'error';
          this.updateMessage ||= 'Update interrupted. Check the installed version.';
        }
      },
      error: err => {
        this.pulling = false;
        this.updateStatus = 'error';
        this.updateMessage = getHttpErrorMessage(err);
      }
    });
  }

  public handleFirmwareVerify(): void {
    this.requestGithubAccess(() => this.verifyFirmware());
  }

  private requestGithubAccess(action: () => void): void {
    if (this.localStorageService.getBool(IGNORE_RELEASE_CHECK_WARNING)) {
      action();
    } else {
      this.pendingGithubAction = action;
      if (this.privacyModal) {
        this.privacyModal.isVisible = true;
      }
    }
  }

  public continueReleaseCheck(skipWarning: boolean): void {
    this.pendingGithubAction?.();
    this.pendingGithubAction = null;
    if (this.privacyModal) {
      this.privacyModal.isVisible = false;
    }

    if (!skipWarning) {
      return;
    }

    this.localStorageService.setBool(IGNORE_RELEASE_CHECK_WARNING, true);
  }

  public verifyFirmware(): void {
    this.verifyStatus = 'checking';
    this.deviceChecksum = null;
    this.releaseChecksum = null;
    this.verifyReleaseUrl = null;

    this.systemService.getFirmwareChecksum().pipe(
      switchMap(checksum => {
        this.deviceChecksum = checksum;
        return this.githubUpdateService.getReleaseByTag(checksum.version).pipe(
          catchError((err: HttpErrorResponse) => {
            if (err.status === 404) {
              return of(null);
            }
            throw err;
          })
        );
      })
    ).subscribe({
      next: release => {
        if (!release) {
          this.verifyStatus = 'no-release';
          return;
        }

        this.verifyReleaseUrl = release.html_url;
        const digest = release.assets?.find(asset => asset.name === 'esp-miner.bin')?.digest;
        if (!digest?.startsWith('sha256:')) {
          this.verifyStatus = 'no-digest';
          return;
        }

        this.releaseChecksum = digest.substring('sha256:'.length).toLowerCase();
        this.verifyStatus = this.releaseChecksum === this.deviceChecksum?.sha256.toLowerCase() ? 'match' : 'mismatch';
      },
      error: err => {
        this.verifyStatus = 'error';
        this.toastrService.error(`Firmware verification failed. ${getHttpErrorMessage(err)}`);
      }
    });
  }

  public switchPartition(label: string): void {
    if (confirm(`Set ${label} as the next boot partition? The device will restart to apply this change.`)) {
      this.systemService.switchBootPartition(label).subscribe({
        next: (resp) => {
          this.toastrService.success(resp.message);
        },
        error: (err) => {
          this.toastrService.error(err.error?.message || err.message || 'Failed to switch partition');
        }
      });
    }
  }

  public restart(): void {
    if (confirm('Are you sure you want to restart the device?')) {
      this.systemService.restart().subscribe({
        next: () => {
          this.toastrService.success('Restart command sent.');
        },
        error: (err) => {
          this.toastrService.error(err.error?.message || err.message || 'Failed to restart device');
        }
      });
    }
  }

  public toggleCustomWWW(checked: boolean): void {
    const value = checked ? 1 : 0;
    this.systemService.updateSystem('', { useCustomWWW: value }).subscribe({
      next: () => {
        this.toastrService.success(
          `Web UI source changed to ${checked ? 'Custom' : 'Embedded'}. A device restart is required to apply the change.`,
          'Setting Saved',
          { timeOut: 8000 }
        );
      },
      error: (err) => {
        this.toastrService.error(`Failed to change Web UI source. ${getHttpErrorMessage(err)}`);
      }
    });
  }
}
