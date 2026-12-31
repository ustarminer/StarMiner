> [!IMPORTANT]
> **You are on `master`, the earlier line.** It holds the firmware of the release `v1.1.5` of June 2026, and its guide is [`readme.md`](../readme.md). Work goes on in [`main`](https://github.com/ustarminer/StarMiner/tree/main), with the two editions that this page describes.

<p align="center">
  <a href="https://ustarminer.github.io"><picture>
    <source media="(min-width: 768px) and (prefers-color-scheme: dark)" srcset="readme/hero-dark.webp">
    <source media="(min-width: 768px) and (prefers-color-scheme: light)" srcset="readme/hero-light.webp">
    <source media="(max-width: 767px) and (prefers-color-scheme: dark)" srcset="readme/hero-phone-dark.webp">
    <source media="(max-width: 767px) and (prefers-color-scheme: light)" srcset="readme/hero-phone-light.webp">
    <img src="readme/hero-light.webp" alt="Open source, now with weight. Three things on one golden line that bends by their weight: the files, 0 g, float above it; the bare circuit board, 21 g; the finished Ustarminer 601a, a home bitcoin miner on its orange stand, 175 g.">
  </picture></a>
</p>

# Ustarminer 601a firmware, formerly StarMiner

Open-source firmware for the Ustarminer 601a, a home bitcoin miner with an ESP32-S3 and a BM1370 mining chip. It is a modified [ESP-Miner](https://github.com/bitaxeorg/ESP-Miner) for Ustarminer boards. It is not the official Bitaxe firmware.

| In short | |
|:--|:--|
| **Download it** | [`V1.0.1-rc.17-cloud.2`](https://github.com/ustarminer/StarMiner/releases/tag/V1.0.1-rc.17-cloud.2), the cloud edition, or [`V1.0.1-rc.17-local.4`](https://github.com/ustarminer/StarMiner/releases/tag/V1.0.1-rc.17-local.4), the local edition. The files are [ready to use](#ready-to-use). [Which one?](#two-editions) |
| **Or build it** | From the same tags, [in four steps](#from-source-to-your-miner), or with every detail in [`BUILD.md`](https://github.com/ustarminer/StarMiner/blob/main/BUILD.md) |
| **Based on** | ESP-Miner commit [`cebfd1ae`](https://github.com/bitaxeorg/ESP-Miner/commit/cebfd1aece6702b42a7a836bf1c7f86be35d4d3b) of 2025-12-24 (v2.13.0b1 + 10 commits) |
| **What is new** | Bluetooth set-up, a service for the phone app at home, voltage tuning, one firmware for 5 V and 12 V boards, the cloud module. [`NOTICE.md`](https://github.com/ustarminer/StarMiner/blob/main/NOTICE.md) lists every changed file. |
| **Licence** | [GPL-3.0](https://github.com/ustarminer/StarMiner/blob/main/LICENSE), the licence of ESP-Miner |
| **Boards** | Ustarminer 601a, 12 V, and 601, 5 V. [Board files](https://github.com/ustarminer/StarMiner-hardware) under CERN-OHL-S-2.0 |
| **The long guide** | [`readme.md`](https://github.com/ustarminer/StarMiner/blob/main/readme.md): the folders, the services, the changes, the versions |

Ustarminer makes the miner. [SatSmith](https://github.com/satsmith) keeps its open work. The design began as the [Bitaxe Gamma 601](https://github.com/bitaxeorg/bitaxeGamma) by bitaxeorg.

## Two editions

The cloud edition is the local edition with one more module, [`main/cloud/`](https://github.com/ustarminer/StarMiner/blob/main/main/cloud/README.md), a page for it in the web interface, and the changes around them that [`NOTICE.md`](https://github.com/ustarminer/StarMiner/blob/main/NOTICE.md) lists.

<p align="center">
  <picture>
    <source media="(max-width: 1011px)" srcset="readme/editions-phone.svg">
    <source media="(prefers-color-scheme: dark)" srcset="readme/editions-dark.svg">
    <img src="readme/editions-light.svg" alt="The firmware as a stack of sheets. Five sheets are the local edition: voltage tuning, cooling and updates; mining, for the pool that you choose; the first set-up, over Bluetooth; the phone app at home, port 10800; the page of the miner, in your browser. The cloud edition is the same five sheets and one more, main/cloud, with a switch that is off until you switch it on.">
  </picture>
</p>

| | Local edition | Cloud edition |
|:--|:--|:--|
| **Control** | at home, in your browser or with the phone app | the same, and with the phone app when you are away |
| **Account** | none | none at home; your GitHub account when you switch the cloud on |
| **Branch** | [`601a-local`](https://github.com/ustarminer/StarMiner/tree/601a-local) | [`601a-cloud`](https://github.com/ustarminer/StarMiner/tree/601a-cloud) |

Not sure? While its cloud is off, the cloud edition works like the local one.

The cloud service is run by Ustarminer and made for genuine Ustarminer miners, also those that were sold as StarMiner. You confirm that yours is one, and you use the service at your own risk. The [terms of use](https://github.com/ustarminer/StarMiner/blob/main/main/cloud/TERMS.md) are short. The phone app is in the [App Store](https://getbitcoinminer.pages.dev/go/app-ios?at=readme), listed as "starminer tool", and on [Google Play](https://getbitcoinminer.pages.dev/go/app-android?at=readme), listed as "starminer".

<sub>Links to the shop and the app stores go through getbitcoinminer.pages.dev, which counts clicks: [what it writes down](https://getbitcoinminer.pages.dev/privacy/#clicks).</sub>

## Who talks to whom

Four lines leave your home. Two are always there. Two wait for you.

<p align="center">
  <picture>
    <source media="(max-width: 1011px)" srcset="readme/who-phone.svg">
    <source media="(prefers-color-scheme: dark)" srcset="readme/who-dark.svg">
    <img src="readme/who-light.svg" alt="Your home, drawn as a house. In it, your browser and your phone talk to your miner, without an account and without a login. Four lines leave the house. To your pool: shares with your worker name go out, work for the chip comes in. To public servers for time, names and blocks: questions and answers. To the cloud service: this line has an open switch, off until you switch it on; then a status without passwords goes out, and signed commands of your app come in. To new firmware: another open switch; a file comes in only when you start an update. The Wi-Fi password and both switches stay in the house.">
  </picture>
</p>

- **Your pool** gets your worker name, the password for this pool, and the shares that the chip finds. You choose it: the source holds no fee and no hidden pool. The settings start with the default pools of ESP-Miner, so enter your own address before you start.
- **Public servers** get questions: what time is it, where is this name, what is the newest block? [Here is each of them](https://github.com/ustarminer/StarMiner/blob/main/readme.md#network-connections).
- **The cloud service** gets the kind of your miner, its status with settings, pools and its address in your network, and the answers to commands. It gets no password. From GitHub it gets your name there and your e-mail address. Like every server, it sees your internet address. The local edition does not have this line at all.
- **New firmware** comes when you start an update, from the address that you give.

Your app signs each command that changes how the miner works. The miner checks the signature, and every value against the range of the board. A new pool from outside needs your yes at home first. Another Wi-Fi network and new firmware are set at home only.

Read on: [each message, each command, and what the signature does not cover](https://github.com/ustarminer/StarMiner/blob/main/main/cloud/README.md#what-leaves-the-miner). Or follow one job from the pool to the chip and back, on [one big drawing](https://ustarminer.github.io/#system).

## Ready to use

You do not have to build anything. **These binaries are built from the open source in this repository:** GitHub built them from the two tags, and each release holds them with their checksums.

| | Cloud edition | Local edition |
|:--|:--|:--|
| **First: the web pages** | [`www.bin`](https://github.com/ustarminer/StarMiner/releases/download/V1.0.1-rc.17-cloud.2/www.bin) | [`www.bin`](https://github.com/ustarminer/StarMiner/releases/download/V1.0.1-rc.17-local.4/www.bin) |
| **Second: the firmware** | [`esp-miner.bin`](https://github.com/ustarminer/StarMiner/releases/download/V1.0.1-rc.17-cloud.2/esp-miner.bin) | [`esp-miner.bin`](https://github.com/ustarminer/StarMiner/releases/download/V1.0.1-rc.17-local.4/esp-miner.bin) |
| **All files** | [the release](https://github.com/ustarminer/StarMiner/releases/tag/V1.0.1-rc.17-cloud.2) | [the release](https://github.com/ustarminer/StarMiner/releases/tag/V1.0.1-rc.17-local.4) |

They are for the 601a and the 601: the firmware detects the board and selects the limits for 12 V or 5 V by itself. The tests ran on a 601a. Take both files from the same column, and keep each edition in a folder of its own, because the names are the same.

**Save the old.** First read the whole flash of your miner into a file, over USB. It holds your present firmware and all your settings, so keep it private. [`BUILD.md`](https://github.com/ustarminer/StarMiner/blob/main/BUILD.md#installing-a-build) has the command that writes it back.

```sh
python3 -m pip install "esptool<5"
python3 -m esptool --chip esp32s3 -p <port> read_flash 0 0x1000000 backup.bin
```

**Send the new,** from a computer in the network of the miner, in the folder with the two files. The display of the miner shows its address: write it in place of `<device-ip>`, without the brackets, for example `192.168.1.50`.

```sh
curl --data-binary "@www.bin" http://<device-ip>/api/system/OTAWWW
```

The miner answers `WWW update complete` and restarts. When its web page is back, send the second file:

```sh
curl --data-binary "@esp-miner.bin" http://<device-ip>/api/system/OTA
```

It answers `Firmware update complete, rebooting now!`. Your settings stay. If a transfer stops, send the same file again.

Check the address first: any miner with ESP-Miner, also a Bitaxe, would take these files. On Windows, use the window of `cmd.exe`; in PowerShell, write `curl.exe`. A miner that already runs one of the two editions also takes the files on its page **Update**.

> [!WARNING]
> 5 V and 12 V power supplies often have the same plug, and a 12 V supply can damage a 5 V board. Please read the [safety note](https://github.com/ustarminer/StarMiner-hardware#safety-note) first.

## From source to your miner

**1. Get the source, at a tag.** The version comes from the tag.

```sh
git clone -b 601a-cloud https://github.com/ustarminer/StarMiner.git
cd StarMiner
git checkout V1.0.1-rc.17-cloud.2
```

**2. Load the tools.** You need ESP-IDF v5.5.2 and Node.js 22. LVGL 9.3.0 goes into the project.

```sh
. $HOME/esp/esp-idf/export.sh
curl -fL -o /tmp/lvgl-9.3.0.zip https://components-file.espressif.com/components/lvgl/lvgl/9.3.0/lvgl__lvgl-v9.3.0.zip
echo "414f35a6cbeb4313ac2ca8324aa2e6c427cfd72acd9e66b172c77be1d9625dfd  /tmp/lvgl-9.3.0.zip" | sha256sum -c -
mkdir -p components/lvgl__lvgl && unzip -q /tmp/lvgl-9.3.0.zip -d components/lvgl__lvgl
```

**3. Build.** It takes a few minutes.

```sh
./package_with_config.sh --release --non-factory --lt-upgrade 601a
```

**4. Install it.** Your two files are in this folder. Save the old and send the new, [as above](#ready-to-use).

```sh
cd firmware/release/nofactory/ota
```

For the local edition, take the branch `601a-local` and the tag `V1.0.1-rc.17-local.4` in step 1. [`BUILD.md`](https://github.com/ustarminer/StarMiner/blob/main/BUILD.md) has the rest: Docker, and all the files that come out.

## What was tested

<p align="center">
  <a href="https://ustarminer.github.io/tests/"><picture>
    <source media="(max-width: 1011px)" srcset="readme/tests-phone.svg">
    <source media="(prefers-color-scheme: dark)" srcset="readme/tests-dark.svg">
    <img src="readme/tests-light.svg" alt="1,128 checks passed, and each square of this wall is one of them. 516 are golden, on the miner itself, 258 for each edition. 612 are violet, in an emulator of its chip: 185 for each edition, 217 for the cloud, 25 unit tests.">
  </picture></a>
</p>

**On real 601a hardware,** each edition ran through the whole device test: 258 checks passed, none failed, two did not apply. The miner mined, restarted, slept and took updates, and it refused damaged files and wrong requests.

**In an emulator,** the firmware met a small cloud on the same computer. This cloud plays the friend first, and then everybody who should not get in. After each of them, the miner was alive and doing its work.

**And who tests the tests?** 72 protections in `main/cloud/` were broken on purpose, one at a time. The tests noticed every one.

[Each check is there to read](https://ustarminer.github.io/tests/), with the answer that came back. And [`test-kit/`](https://github.com/ustarminer/StarMiner/blob/main/test-kit/README.md) is there to run them on your own miner. Without further arguments, this one only reads:

```sh
python3 test-kit/device/device_test.py 192.168.1.50
```

GitHub repeats the build and the software tests for each push to `main` and to the two editions:

[![Build of the cloud edition](https://github.com/ustarminer/StarMiner/actions/workflows/build.yml/badge.svg?branch=601a-cloud)](https://github.com/ustarminer/StarMiner/actions/workflows/build.yml?query=branch%3A601a-cloud) [![Software tests of the cloud edition](https://github.com/ustarminer/StarMiner/actions/workflows/software-tests.yml/badge.svg?branch=601a-cloud)](https://github.com/ustarminer/StarMiner/actions/workflows/software-tests.yml?query=branch%3A601a-cloud)

## Where everything is

<p align="center">
  <picture>
    <source media="(max-width: 1011px)" srcset="readme/branches-phone.svg">
    <source media="(prefers-color-scheme: dark)" srcset="readme/branches-dark.svg">
    <img src="readme/branches-light.svg" alt="The branches as railway lines. ESP-Miner by bitaxeorg is the line at the top: this is where all of this comes from, and it goes on. At its commit cebfd1ae of December 2025 a golden line leaves it, with three stations: 601a-local with the tag V1.0.1-rc.17-local.4, 601a-cloud with the tag V1.0.1-rc.17-cloud.2, and main, where work goes on and where pull requests go. Two short lines end early: master of June 2026, the earlier line with the release v1.1.5, and 601a of August 2026, an earlier branch of the maker.">
  </picture>
</p>

| Branch | What it is |
|:--|:--|
| [`main`](https://github.com/ustarminer/StarMiner/tree/main) | Work goes on here, from the cloud edition on. Pull requests go here. |
| [`601a-local`](https://github.com/ustarminer/StarMiner/tree/601a-local) | The local edition, released as `V1.0.1-rc.17-local.4`. |
| [`601a-cloud`](https://github.com/ustarminer/StarMiner/tree/601a-cloud) | The cloud edition, released as `V1.0.1-rc.17-cloud.2`. |
| [`master`](https://github.com/ustarminer/StarMiner/tree/master) | The earlier line, on ESP-Miner of June 2026, with the release `v1.1.5`. |
| [`601a`](https://github.com/ustarminer/StarMiner/tree/601a) | An earlier branch of the maker: ESP-Miner of August 2026 and one settings file. |

And around this repository runs one trace with six pads. Each pad is a door:

<p align="center">
<a href="https://ustarminer.github.io"><picture><source media="(max-width: 1011px)" srcset="readme/doors/3d-phone.svg"><source media="(prefers-color-scheme: dark)" srcset="readme/doors/3d-dark.svg"><img align="top" src="readme/doors/3d-light.svg" alt="Open it in 3D: the miner, piece by piece"></picture></a
><a href="https://ustarminer.github.io/film/"><picture><source media="(max-width: 1011px)" srcset="readme/doors/film-phone.svg"><source media="(prefers-color-scheme: dark)" srcset="readme/doors/film-dark.svg"><img align="top" src="readme/doors/film-light.svg" alt="Watch the film: from the plug into the chip"></picture></a
><a href="https://github.com/ustarminer/StarMiner-hardware"><picture><source media="(max-width: 1011px)" srcset="readme/doors/board-phone.svg"><source media="(prefers-color-scheme: dark)" srcset="readme/doors/board-dark.svg"><img align="top" src="readme/doors/board-light.svg" alt="Board files: KiCad, Gerber, parts lists"></picture></a
><a href="https://satsmith.github.io/repair/"><picture><source media="(max-width: 1011px)" srcset="readme/doors/repair-phone.svg"><source media="(prefers-color-scheme: dark)" srcset="readme/doors/repair-dark.svg"><img align="top" src="readme/doors/repair-light.svg" alt="Repair one: what the display says, and why"></picture></a
><a href="https://satsmith.pages.dev/play/"><picture><source media="(max-width: 1011px)" srcset="readme/doors/play-phone.svg"><source media="(prefers-color-scheme: dark)" srcset="readme/doors/play-dark.svg"><img align="top" src="readme/doors/play-light.svg" alt="Play: two games in your browser"></picture></a
><a href="https://getbitcoinminer.pages.dev"><picture><source media="(max-width: 1011px)" srcset="readme/doors/get-phone.svg"><source media="(prefers-color-scheme: dark)" srcset="readme/doors/get-dark.svg"><img align="top" src="readme/doors/get-light.svg" alt="Get one: finished, or in parts"></picture></a>
</p>

Also open: [one round of SHA-256](https://github.com/satsmith/open-mining-chip-simple), from Verilog to a finished layout.

## Help

- **A new miner?** [Set it up](https://ustarminer.github.io/setup/): Wi-Fi, pool, your address. **One that does not work?** [Start with its display](https://satsmith.github.io/repair/).
- **A question, or something does not work?** [Open an issue](https://github.com/ustarminer/StarMiner/issues/new/choose). Two short forms ask for what we need.
- **An order, a delivery or the phone app?** Write to support@ustarminer.com.
- **Something to improve?** Send a pull request to `main`. Say what you changed, why, and how you tried it.
- **Good for every Bitaxe, too?** Then please offer it to [ESP-Miner](https://github.com/bitaxeorg/ESP-Miner) as well. That is where this firmware comes from.
- **A security problem?** Please tell us in private: [how to report it](SECURITY.md).

## Thank you

First of all, [bitaxeorg](https://github.com/bitaxeorg). This firmware is built on [ESP-Miner](https://github.com/bitaxeorg/ESP-Miner), and the board on the [Bitaxe Gamma 601](https://github.com/bitaxeorg/bitaxeGamma). They made both in the open. That is why this work is possible, and why it stays open.

[Ustarminer](https://github.com/ustarminer), formerly StarMiner, makes the miner and develops the firmware for its boards. [SatSmith](https://satsmith.github.io) keeps the repositories and the open files.

## Licences and names

The firmware is licensed under the [GPL-3.0](https://github.com/ustarminer/StarMiner/blob/main/LICENSE), the board files under the CERN-OHL-S-2.0. Both come as they are, without any warranty.

Bitaxe is the name of its owners. It stands here, and in the print of the board, only to say where the design comes from. The mining chip on the board is the BM1370 by Bitmain. The phone app and the cloud service are run by Ustarminer, and the miner works without them.

In the picture at the top, the miner was weighed, with its printed stand and without adapter and cable; the board is calculated from its files. The picture is © 2026 SatSmith, with [rules of its own](https://satsmith.pages.dev/rights/). The drawings on this page come with the licence of the firmware.
