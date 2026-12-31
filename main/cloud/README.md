# The cloud part of the firmware

This folder holds everything that talks to the cloud service, so that the phone app can show and control your miner when you are not at home. It is **off until you switch it on**, and mining, the web interface and the app at home work without it. The service is for genuine Ustarminer miners, also those that were sold as StarMiner. When you accept the [terms of use](./TERMS.md), you confirm that yours is one. If that is not true, the service can be stopped for the miner and for the whole account, and any loss is your own risk. The terms are short.

- [Switching it on](#switching-it-on)
- [What leaves the miner](#what-leaves-the-miner)
- [What the miner accepts](#what-the-miner-accepts)
- [How it is protected](#how-it-is-protected)
- [Your own server](#your-own-server)
- [The files](#the-files)
- [Tests](#tests)

## Switching it on

1. The miner runs this firmware ([BUILD.md](../../BUILD.md#installing-a-build) shows how to install it) and is on your Wi-Fi.
2. Open the page **Cloud** in the web interface of the miner, read the [terms of use](./TERMS.md), confirm that this is your genuine miner, and press **Verify with GitHub**.
3. The page shows a code. Enter it at `github.com/login/device` and confirm there. GitHub names **StarMiner Cloud**, which asks to read your e-mail address and for nothing else. If you see something different there, cancel it.
4. The page says **Connected**. Now add the miner in the phone app. The app is in the [App Store](https://apps.apple.com/us/app/starminer-tool/id6770443918), listed as "starminer tool", and on [Google Play](https://play.google.com/store/apps/details?id=com.starminer.app), listed as "starminer". Do this at home, with the phone in the same network as the miner. If the app already has this miner, for example from the earlier firmware, add it again: the verification has given the miner a new key for the app, and commands that are signed with the old one do nothing.

Why GitHub? So that there is an account with an e-mail address behind every miner. Your miner has one place in the cloud, and it is yours. It also lets us reach you when there is a security fix. GitHub is asked two things, once: who you are, and what your e-mail address is. After that you can take the permission back in your [GitHub settings](https://github.com/settings/applications), and your miner stays connected.

**Disconnect** switches the cloud off, and a factory reset does the same. **Give up this miner** makes the cloud forget it, for the day when you sell it. You can pull the plug right after you have pressed it: the miner starts disconnected, and with the pools locked. If the cloud cannot be reached at that moment, the miner is disconnected all the same, and the page asks you to try again.

## What leaves the miner

There is one connection, and it carries small JSON texts over MQTT inside TLS. A topic looks like `starminer/v1/<id of the miner>/status`.

| Message | When | What is in it |
|---|---|---|
| `hello` | once for each connection | versions of firmware and SDK, model, hardware revision, Bluetooth address, address in your own network, time zone, mode of work, pools (address, port, user) and schedules |
| `status` | every 15 seconds; every 5 seconds for a short time after a change | the same report that the local network service gives: hash rate, temperatures, fan, power, frequency, voltage, shares, pools, settings |
| `result` | after a command | which command it was, and how it went |
| `verify` | when you press the button | the firmware version, which version of the terms you have accepted, whether you want news, and the key that was good until now |
| `release` | when you give the miner up | nothing |

Passwords of pools and of your Wi-Fi stay at home. The firmware writes `*****` in their place, and `cloud_protocol.c` looks through every text once more before it goes out.

The server also sees your public internet address, like every server that you connect to. The page tells you what is kept before you press the button.

## What the miner accepts

| Command | Needs the signature of your app |
|---|---|
| "are you there?", "what does your clock say?", "an app has added you", "an app has removed you" | no, the cloud sends these itself. None of them changes how the miner mines, and none of them opens it for somebody new: after "removed", an app in your own network can add the miner again, and Bluetooth stays closed for new phones |
| on, off, sleep, restart, power mode, LED, read or change the schedule, read the pools and the name of the Wi-Fi | yes |
| frequency and voltage, inside the range that the board is made for | yes |
| another pool, another wallet address | yes, and only after you have allowed it on the page **Cloud**. It is off until then, and again after a factory reset or when you give the miner up |
| reset | yes. The miner confirms it and changes nothing: the factory settings come back only at home, with the button or over Bluetooth |
| new firmware, another Wi-Fi network | refused, whoever asks; both are done at home |

Everything that is not on this list is refused, too.

## How it is protected

**The miner checks the server.** The certificate has to come from an authority in the list of ESP-IDF, and it has to carry the name of the server. Both are always checked, and there is no switch for it. Its date is not looked at, because a miner does not know what day it is when it starts.

**The server checks the miner.** When you verify it, the miner makes a secret of 32 random bytes. The secret stays in its flash memory. What it shows to the server is a key calculated from the secret and the name of the server, so another server gets another key.

**The owner signs.** The app and the miner share a key that no server has. A command without the right signature does nothing, even if it comes from the real server: the cloud can say "power off" as often as it likes. The signature covers the miner, the command and the time, and it works once.

**What the signature does not cover** are the values that come with a command, because the app does not sign them. So a cloud that lies could change a value on the way: another frequency, another power mode, another hour in the schedule. It could not leave the range that the miner allows, and the miner checks the values one by one. A wrong frequency is a nuisance, but a wrong pool is your money. So the miner takes a new pool from outside only if you have allowed that on the page **Cloud**. If you do, look at the pools in the web interface after a change: that is what has arrived.

**How long a signature is good.** Five minutes, by a clock of the miner that starts at a new random number for every connection, and every hour. The app learns from the cloud what this clock says. So a cloud that lies could keep a command back for a while, but never for much longer than an hour, and nobody can collect signatures for next week.

**Nothing is taken as it comes.** A message may have 4096 bytes and a few levels of brackets, and there is a limit to the number of messages and commands in a minute. The firmware never sees the original of a command: the values that passed the checks are written into a new one, so a trick that hides in the original stays behind.

**The buttons are for people at home.** The page accepts requests from the local network only, only under a local name, and not from another web site that happens to be open in your browser.

**Has your miner been in other hands?** Whoever had it on the table could have read its flash memory and copied the secret. A copy does not get a place of its own: it shares yours, the two push each other out, and the page of your miner says that the key is in use elsewhere. **Make a new key** ends that at once. Whoever does it first keeps the place, so if the page says that your key is in use elsewhere, do not wait. If the other one was faster, your miner says that the cloud does not know its key: then write to support@ustarminer.com.

**Have you found a security problem** in this part of the firmware or in the service? Please write to support@ustarminer.com. `SECURITY.md` in the top folder is the text of ESP-Miner and leads to its maintainers.

## Your own server

The name of the server is a build setting, and the default is `cloud.ustarminer.com`. In `idf.py menuconfig` it is under *StarMiner Cloud*, or you write your own into `sdkconfig`:

```
CONFIG_STARMINER_CLOUD_HOST="cloud.example.com"
CONFIG_STARMINER_CLOUD_PORT=8883
```

After a change of the name, build with `--fullclean`: without it, the script packs the files of the last build. With an empty name you get a firmware without a cloud. The page then says so, and nothing in this folder opens a connection.

The page shows a link for signing in only when it is the page of GitHub for such codes, or a page of Ustarminer. If your server sends people somewhere else, add the place to `link_is_ours()` in `cloud_protocol.c`.

The comments in `cloud_protocol.h` describe the messages, and `test-kit/emulator/cloud/server.py` is a small server that speaks them. It is made for tests, but it shows all that a server has to say.

## The files

```
cloud_page.c        the address /api/system/cloud of the web interface
cloud_web.c         what the page may ask for, and what it gets to see
cloud_miner.c       the connection to the rest of the firmware: reports, commands, settings, app
cloud_link.c        the task and the connection; the only file that knows the network
cloud_plan.c        when to connect, how long to wait, what to do with an answer
cloud_protocol.c    every text that comes in or goes out, and every check
cloud_identity.c    the secret, and what the miner remembers in its flash memory
```

`cloud_protocol.c`, `cloud_plan.c` and `cloud_web.c` know nothing about the chip. They only work with texts and numbers, so they can be compiled and tested on any computer. A good place to start reading is `cloud_protocol.h`, and after that `cloud_link.h`.

The page itself is `main/http_server/axe-os/src/app/components/cloud/`.

## Tests

`test-kit/host/cloud.sh` compiles the three files that know nothing about the chip and asks them what they do: with every message and every command, right and wrong ones, and with two million events in random order. Then it feeds them broken messages.

`test-kit/emulator/firmware.sh` starts the whole firmware in the ESP32-S3 emulator, together with the small server. The server plays the friendly cloud first and then everybody who should not get in: wrong certificates, stolen and repeated signatures, commands that do not exist, broken and endless messages. After each of them, the miner has to be alive and doing its work.
