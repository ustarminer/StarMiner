# StarMiner operations

The firmware works without an external service. **Operations** in AxeOS is called **Pilotage** in French. Change language on that page. Some diagnostic messages and protocol identifiers stay in English. Use a trusted management network. Neither the device HTTP API nor the optional history service is designed for public access.

## On the miner

1. Confirm a 12 V StarMiner marked 601a with the matching configuration and original power supply. Review [the hardware and tuning limits](AUTOTUNE.md). Never connect 12 V to a stock 5 V Gamma.
2. Open Settings to start an AutoTune profile. Operations shows the best measured J/TH and the last 48 local entries since boot. A zero efficiency in an entry means the trial did not produce a validated measurement. The estimated power ceiling can be lowered to 18–27 W. The lower of this ceiling and the profile limit applies to AutoTune. Manual operation is outside this limit. A ceiling below baseline power can stop mining.
3. Enable quiet mode immediately or set a daily interval in **UTC**. Enable time sync in Network and restart for scheduled use. Overnight intervals are supported. The immediate flag takes priority. The supported board is capped at 450 MHz in quiet mode. A daytime tune waits for a stable, cool quiet point before resuming. Choose OLED rotation, statistics, mining or Wi-Fi and optionally let the screen sleep during quiet hours. A button press wakes it.
4. The optional 601a watchdog pauses after 120 seconds of missing hashing or stale measurements while mining with work available. Investigate cooling, power, telemetry and pool connectivity before resuming. Stop a halted AutoTune session first. Nothing automatically restarts a safety stop.
5. The price field starts at an illustrative EUR 0.20/kWh. Projections use current estimated device power over 24 hours and 30 days. Annual solo odds assume constant network difficulty and the last hour's average rate. Neither includes future network changes or pool acceptance. Check energy use with a wall meter.
6. Export and import cover operating preferences only. The import stages values for review before saving. It excludes network credentials, pool accounts, the physical lock, device-specific saved tuning points and manual electrical settings. Price, language and the history URL stay in the browser.

Enable the pool lock only with a working OLED and BOOT button. For changes to the lock or locked pool settings, compare the code returned for **your request** with the OLED, hold BOOT for two seconds and retry the identical request within 45 seconds. One approval covers one request. Ignore unsolicited prompts. Locked pool changes over BLE setup are rejected. This is a physical check for pool edits. Other management endpoints remain network-accessible. It cannot protect against reflashing or a compromised firmware image.

## Optional service

Run one instance and a separate data volume per miner on a trusted LAN host with Docker Compose. Use a resolvable local address. If multicast DNS is unavailable inside Docker, set MINER_URL to the miner's LAN IP. AXEOS_ORIGIN must match the browser's scheme, hostname and port without a trailing slash. The default port binding only accepts local connections. For direct browser access set HISTORY_BIND to the server's LAN address and restrict port 9080 by firewall. CORS does not authenticate clients.

```sh
cd integrations/bridge
cp .env.example .env
chmod 600 .env
# Edit .env before starting
docker compose up -d --build
docker compose logs --tail 30 bridge
```

- Enter the bridge origin, for example `http://monitor.lan:9080`, under Operations and load the charts. The service polls the miner about every 10 seconds. SQLite retains up to 31 days. The browser requests `/history/1`, `/history/7` or `/history/30` for graphs, up to 100 recent events, observed seconds and estimated kWh. Gaps over 30 seconds are excluded from energy calculations. Use `/metrics` for Prometheus. Stop with `docker compose down` to preserve the data volume.
- Set MQTT_HOST to enable discovery. Choose a unique DEVICE_ID, a dedicated account and broker ACLs. Use MQTT_TLS=1 with the broker's TLS port and a trusted certificate. Allow discovery configuration writes for this device under `homeassistant` and publications under `starminer/<DEVICE_ID>/`. Only trusted automation clients should be able to publish commands or events.
- Commands default to disabled. To opt in set ALLOW_COMMANDS=1 and grant the bridge read permission on `starminer/<DEVICE_ID>/command`. Send a non-retained payload from `pause`, `resume`, `restart`, `eco`, `balanced`, `performance`, `off`, `quiet_on`, `quiet_off` or `check`. The latter reads the latest stable release tag, never installs it. Inspect `ack` and then `state` for the actual result. Profile changes use the same stop and resume rules as AxeOS. No raw voltages, pool credentials or arbitrary URLs are accepted.
- TELEGRAM_TOKEN and TELEGRAM_CHAT are optional. If set, the service sends event notifications to Telegram. Keep secrets in the external environment. For mobile notifications without Telegram, use the discovered MQTT event entity in a local automation and select your mobile notification action.

## Local event contract

With DEVICE_ID=starminer, the MQTT topic is `starminer/starminer/event`. The following sample represents a **local block candidate**. It does not confirm acceptance by the pool or the Bitcoin network.

```json
{"event_type":"block_found","id":"starminer-block_found-987-1","timestamp":1800000000,"boot":987,"count":1,"height":999999,"difficulty":123456789012345}
```

The detection counter is independent of the display counter. The first poll establishes a baseline. Later polls detect count increases, including across observed boot IDs. Timestamp is the bridge observation time. Height and difficulty describe the latest local detection and may be absent on older events in a batch. Polling can miss detections if the miner reboots before a poll. Events are non-retained, QoS 1, and may be redelivered. Deduplicate by id before triggering side effects. Pending events are stored locally during broker outages. Other event types include new_record, pool_changed, fault, recovered, offline, online, paused, running, thermal_warning, low_hashrate, pool_unavailable and update. The service publishes selected measurements and hashes pool details locally for change detection. It does not publish usernames or passwords.

The optional [Home Assistant package](integrations/bridge/homeassistant.example.yaml) expects the default topic and a configured MQTT integration. Adapt the topic for other device IDs. Load it as a package, validate your configuration and listen for `starminer_block_found` in Developer Tools. The example guards against consecutive duplicate IDs. Attach personal actions in Home Assistant. For irreversible actions, persist all processed IDs and verify acceptance separately.

## OTA trust and recovery

The default public pin is empty. Development builds are unsigned. The normal GitHub pull checks still apply. To require signatures, keep a P-256 private key outside this checkout, install the Python cryptography dependency and provision only its public key.

```sh
python3 -m pip install 'cryptography>=44,<51'
python3 tools/sign_ota.py pin /secure/path/public.pem
python3 tools/test_ota_signature.py
```

Review and commit only the public pin in main/ota_trust.h. Protect the release workflow and tags. Store the matching private PEM as the GitHub Actions secret OTA_SIGNING_KEY. The stable release workflow signs the app before packaging its checksum. A mismatched or incomplete pair fails signing. Bootstrap a trusted build via a verified path. After provisioning, the app checks ECDSA P-256 over SHA-256 for HTTP uploads, GitHub pulls and API partition changes. Unsigned development artifacts will be rejected. Custom web content is disabled in this mode. This is application-level verification with no eFuse changes, secure boot provisioning or guaranteed downgrade protection.

**An OTA app upload does not replace the bootloader.** Automatic rollback requires a rollback-capable bootloader, a pending verification state and a usable previous image. This build enables ESP-IDF bootloader rollback for newly built bootloaders. A pending app checks web and hardware initialization, voltage telemetry and operating state for 30–90 seconds. Missing Internet access alone is allowed. Test both a successful update and a failed boot on a spare device with serial recovery available. Do not rely on rollback on an existing board until its bootloader and previous image are verified. Use only the application esp-miner.bin for browser OTA.
