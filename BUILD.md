# Building the Ustarminer 601a firmware, cloud edition

This guide builds the firmware from the tag `V1.0.1-rc.17-cloud.2` of the `601a-cloud` branch and explains the output files and the ways to install them. The commands in the section "Build steps" were run for this tag on 2026-12-31, in the Docker image of the section "Building in Docker".

## Contents

- [Requirements](#requirements)
- [Build steps](#build-steps)
- [Building in Docker](#building-in-docker)
- [Output files](#output-files)
- [The same commit gives the same files](#the-same-commit-gives-the-same-files)
- [Options of the build script](#options-of-the-build-script)
- [What the build script does](#what-the-build-script-does)
- [Flash layout](#flash-layout)
- [Installing a build](#installing-a-build)
- [Checking the result](#checking-the-result)

## Requirements

| | |
|---|---|
| ESP-IDF | v5.5.2 |
| Node.js | version 22 with npm; the build also makes the AxeOS web interface |
| LVGL | version 9.3.0, placed in `components/lvgl__lvgl/` (step 3) |
| Other tools | git, bash, curl, unzip; Python 3 comes with ESP-IDF |
| Network access during the build | the ESP Component Registry (`espressif/esp_lcd_sh1107` 1.1.0 and `espressif/esp_lvgl_port` 2.6.3, as listed in `main/idf_component.yml`) and the npm registry |
| Source | a git clone with the tag, because the version string comes from `git describe` |

## Build steps

### Step 1: get the source at a tag

```sh
git clone -b 601a-cloud https://github.com/ustarminer/StarMiner.git
cd StarMiner
git checkout V1.0.1-rc.17-cloud.2
```

This tag holds the source, this guide, the readme, the test kit and the workflow files. The tags with `-local` in their name belong to the local edition; their build guide is on the branch [`601a-local`](https://github.com/ustarminer/StarMiner/tree/601a-local).

### Step 2: load ESP-IDF v5.5.2

```sh
. $HOME/esp/esp-idf/export.sh
```

The path depends on the installation. In the Docker image below, ESP-IDF is already loaded.

### Step 3: put LVGL 9.3.0 into the project

```sh
curl -fL -o /tmp/lvgl-9.3.0.zip https://components-file.espressif.com/components/lvgl/lvgl/9.3.0/lvgl__lvgl-v9.3.0.zip
echo "414f35a6cbeb4313ac2ca8324aa2e6c427cfd72acd9e66b172c77be1d9625dfd  /tmp/lvgl-9.3.0.zip" | sha256sum -c -
mkdir -p components/lvgl__lvgl && unzip -q /tmp/lvgl-9.3.0.zip -d components/lvgl__lvgl
```

The firmware needs LVGL 9.3.0 exactly. A component in the `components/` folder of the project takes priority over a downloaded one, so this step fixes the version. Without this step, a test build on 2026-12-21 also fetched LVGL 9.6.1 and stopped in `main/screen.c` with the error `implicit declaration of function 'lv_text_get_width'`.

The name of the cloud server is a setting of the build, `CONFIG_STARMINER_CLOUD_HOST` in `main/Kconfig.projbuild`. The default is `cloud.ustarminer.com`. [Your own server](./main/cloud/README.md#your-own-server) shows how to change it, and how to build a firmware without a cloud.

### Step 4: build

```sh
./package_with_config.sh --release --non-factory --lt-upgrade 601a
```

A build takes a few minutes on four CPU cores. If you have built another tag or another edition in this folder before, add `--fullclean`: without it, the script packs the files of that build under the name of this tag.

## Building in Docker

The test builds used the official ESP-IDF image with Node.js 22 added. Save these two lines as `Dockerfile` in an empty folder:

```dockerfile
FROM espressif/idf:v5.5.2
RUN curl -fsSL https://deb.nodesource.com/setup_22.x | bash - && apt-get install -y nodejs && rm -rf /var/lib/apt/lists/*
```

Then build the image and start a container:

```sh
docker build -t starminer-build .
mkdir -p out
docker run --rm -it -v "$PWD/out":/out starminer-build bash
```

Inside the container, run steps 1, 3 and 4. Then copy the results to the shared folder:

```sh
cp -r firmware /out/
```

## Output files

The files are written under `firmware/release/nofactory/`. The sizes are those of the test build of `V1.0.1-rc.17-cloud.2`.

| File | Size in bytes | Content |
|---|---:|---|
| `601a.nofactory.release.<tag>.bin` | 15,802,368 | complete image for address `0x0`: boot loader, partition table, settings partition, application, web interface |
| `ota/esp-miner.bin` | 2,225,152 | application, for the update page of AxeOS |
| `ota/www.bin` | 3,145,728 | web interface, for the update page of AxeOS |
| `lt_upgrade_packages/LT_001_601a_v5.5.2_<tag>_<date>-000000_ota.tar.gz` | 5,370,920 | upgrade bundle for the upgrade manager in `main/upgrade/` |

The folder `lt_upgrade_packages/` also holds the parts of the bundle with the endings `.bin`, `.www` and `.param`. The bundle keeps the file ending `.tar.gz`, but it is not a gzip archive: it is the format of `main/upgrade/upgrade_bundle.h`, a header with the sizes and MD5 checksums of the two images, followed by the web interface image and the application image.

## The same commit gives the same files

From `V1.0.1-rc.17-cloud.2` on, two builds of the same commit give the same files, byte for byte. So everybody can check that a firmware file was made from the source code in this repository: build the same commit and compare the checksums.

```sh
cd firmware/release/nofactory && sha256sum *.bin ota/*.bin
```

Three things have to be the same:

- **The commit.** Use a git clone with the tags and without changes in it. The version string comes from `git describe`, and the date in the firmware is the date of the commit.
- **The tools.** Use the Docker image above.
- **The way.** Use `package_with_config.sh`, not `idf.py build`, in a new clone or with `--fullclean`.

The folder, the computer and the time of the build make no difference.

## Options of the build script

`package_with_config.sh --help` prints the full list. The main options:

| Option | Effect |
|---|---|
| `--release` or `--debug` | log level: warnings only, or information messages |
| `--non-factory` or `--factory` | value of `selftest` in the settings partition: `0` starts normal operation, `1` starts the factory self-test |
| `--lt-upgrade` | also makes the upgrade bundle |
| `--fullclean` | cleans first. Use it after every change to the source or the configuration: without it, the script packs the files of the last build |
| `--rebuild` | compiles the source again without cleaning, with the configuration of the last build |
| `601a` | the target: the board settings come from `config-601a.cvs`, and hardware revision detection is on |

The script also accepts the targets `601` and `601x`. These targets are built without hardware revision detection, so the firmware does not select the input limits from the board. For Ustarminer 601 and 601a boards, install only builds of the target `601a`. The test builds used `601a`.

The option `--efuse-backfill-only` builds a recovery application for production that writes the serial number into eFuse. A write to eFuse cannot be undone. A normal build does not need this option.

## What the build script does

1. It builds the firmware with `idf.py` in its own build folder under `build/`. It adds the log level and, for the target `601a`, `CONFIG_BOARD_POWER_INPUT_ADC_DETECT_ENABLED=y` to the configuration. The files `sdkconfig` and `sdkconfig.defaults` are not changed.
2. The build of the web interface runs `npm` in `main/http_server/axe-os/` and packs the result into `www.bin`.
3. It makes the settings partition from `config-601a.cvs` with the NVS partition generator of ESP-IDF.
4. It merges the boot loader, the partition table, the settings partition, the application and the web interface into one image with `merge_bin.sh`.
5. With `--lt-upgrade`, it makes the upgrade bundle from the application and the web interface.

## Flash layout

From `partitions.csv` (16 MB flash):

| Partition | Offset | Size | Content |
|---|---|---|---|
| `nvs` | `0x9000` | 24 KB | settings |
| `phy_init` | `0xf000` | 4 KB | radio calibration data |
| `factory` | `0x10000` | 4 MB | application |
| `www` | `0x410000` | 3 MB | web interface (SPIFFS) |
| `ota_0` | `0x710000` | 4 MB | first OTA slot |
| `ota_1` | `0xb10000` | 4 MB | second OTA slot |
| `otadata` | `0xf10000` | 8 KB | selection of the OTA slot |
| `coredump` | `0xf12000` | 64 KB | core dump |
| `aging_nvs` | `0xf22000` | 64 KB | temperature history of the ageing test |

The boot loader is at `0x0` and the partition table at `0x8000`.

## Installing a build

The firmware configuration does not use Secure Boot or flash encryption, so a build can be installed without a key. The files of this section are those of your own build or of a release. The release [`V1.0.1-rc.17-cloud.2`](https://github.com/ustarminer/StarMiner/releases/tag/V1.0.1-rc.17-cloud.2) holds them ready to use: GitHub built these binaries from the open source, at this tag; the files of the local edition are in the release [`V1.0.1-rc.17-local.4`](https://github.com/ustarminer/StarMiner/releases/tag/V1.0.1-rc.17-local.4). The files of the release `v1.1.5` belong to the earlier line, the branch `master`.

The commands run in the folder with the output files, `firmware/release/nofactory/`. After a build in Docker, this is `out/firmware/release/nofactory/` on your computer. For the files of a release, use the folder with your download and leave out `ota/`. `esptool.py` comes with ESP-IDF; after a build in Docker, install it on the computer that the miner is connected to: `pip install "esptool<5"`.

### First, save the present flash contents

Leave the miner on its power supply: its USB-C port carries data only. Connect this port to a USB-A port of the computer. If the computer has only USB-C, use a USB-A adapter at the computer and a cable from USB-A to USB-C. `<port>` is then `/dev/cu.usbmodem...` on macOS, `/dev/ttyACM0` on Linux and a `COM` port on Windows.

```sh
esptool.py --chip esp32s3 -p <port> read_flash 0 0x1000000 backup.bin
```

This command reads the whole 16 MB flash into a file. Do this before the first installation, also when you install over the web interface: the file is the way back to the firmware that is on the miner now. This command returns this same device to that state, with the settings of that day:

```sh
esptool.py --chip esp32s3 -p <port> write_flash 0x0 backup.bin
```

The file contains all settings of the device, so keep it private.

### Over the web interface

Open `http://<device-ip>`, go to the update page, and upload `www.bin` first and then `esp-miner.bin` from the `ota/` folder. The page checks the two file names. This way writes the web interface partition and an OTA slot; the settings partition stays as it is.

The page is available from `V1.0.1-rc.17-local.3` on. Earlier versions, such as the firmware `V1.0.1-rc.17`, show a notice against third-party firmware in its place. A build of the target `601a` from this repository is made for this miner: `V1.0.1-rc.17-local.3` was installed over `V1.0.1-rc.17` with the two commands below, and all settings stayed as they were. A device with an earlier version takes the same two files from the command line:

```sh
curl --data-binary @ota/www.bin http://<device-ip>/api/system/OTAWWW
curl --data-binary @ota/esp-miner.bin http://<device-ip>/api/system/OTA
```

The miner restarts after each file. Send the second one when its web page is back.

### Over USB

```sh
esptool.py --chip esp32s3 -p <port> -b 921600 write_flash 0x0 601a.nofactory.release.<tag>.bin
```

The complete image replaces the boot loader, the partition table, the settings partition, the application and the web interface. The device then starts with the default settings from `config-601a.cvs`. Its earlier settings and the factory data in the settings partition are no longer in the flash, so save the flash contents first, as described above. Set the Wi-Fi, the pool and the pool account again after the first start. `flashing.md` describes flashing over USB in more detail, including the batch flashing tool `tools/flash_esp32s3_firmware.py`.

### After the installation

The cloud is off after the installation, and the service line of the display shows `unreg` or `offline`. The page **Cloud** of the web interface switches it on. The Bluetooth setup service, AxeOS and the local TCP service start in the same way with and without it. The checks that were run on the test build are listed in the readme.

The safety note of the [hardware repository](https://github.com/ustarminer/StarMiner-hardware#safety-note) about 5 V and 12 V boards and power supplies applies to every installation. Its sentence about `config-601a.cvs` means the file in that repository, which holds the 12 V limits of the power stage. The file of the same name on this branch holds no such limits: in a build of the target `601a`, the firmware detects the board revision and selects the limits for 5 V or 12 V by itself.

## Checking the result

```sh
curl http://<device-ip>/api/system/info
```

The reply contains `version` (the tag that was built), `idfVersion`, `boardVersion` (the hardware ID, for example `601a-2`) and `runningPartition`.
