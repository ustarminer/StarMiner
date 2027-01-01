# StarMiner firmware V1.0.1-rc.10, the complete source

This is the firmware `V1.0.1-rc.10` of 14 September 2026, as it was shipped on the 601a: the complete source, with its original HTTP/MQTT client. Ustarminer is the new name of StarMiner.

> [!IMPORTANT]
> **For your miner, take the present firmware** from the [releases](https://github.com/ustarminer/StarMiner/releases). This older version is here to read, to build and to compare. [What owners should do](https://ustarminer.github.io/firmware/#owners)

| | |
|:--|:--|
| **Source** | the tag `V1.0.1-rc.10`, made from commit `ee00d48f` of the development repository |
| **Based on** | ESP-Miner [`cebfd1ae`](https://github.com/bitaxeorg/ESP-Miner/commit/cebfd1aece6702b42a7a836bf1c7f86be35d4d3b) of 2025-12-24 (v2.13.0b1 + 10 commits). [Every change since then](https://github.com/ustarminer/StarMiner/compare/cebfd1aece6702b42a7a836bf1c7f86be35d4d3b...V1.0.1-rc.10) |
| **The client** | [`http_client_sm.c`](../main/http_client/http_client_sm.c), [`http_client_core.c`](../main/http_client/http_client_core.c), [`http_client_payload.c`](../main/http_client/http_client_payload.c) and [`mqtt_client.c`](../main/mqtt/mqtt_client.c) |
| **Build it** | [`BUILD.md`](../BUILD.md), in four steps |
| **Notice** | [`NOTICE.md`](../NOTICE.md) says what was changed |
| **Licence** | [GPL-3.0](../LICENSE), the licence of ESP-Miner |

The open edition `V1.0.1-rc.10-local.1` was made from this source and works without the cloud. This shows the difference:

```sh
git diff V1.0.1-rc.10-local.1 V1.0.1-rc.10 -- main
```
