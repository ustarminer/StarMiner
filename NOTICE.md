# NOTICE

This is a modified version of ESP-Miner (https://github.com/bitaxeorg/ESP-Miner),
licensed under the GNU General Public License v3.0 (see LICENSE).

- Version: `V1.0.1-rc.10`, the complete source of the firmware, with the HTTP/MQTT client
- Based on upstream ESP-Miner commit `cebfd1ae` (2025-12-24, v2.13.0b1 + 10 commits)
- Modified by the StarMiner firmware team between 2026-01-07 and 2026-09-14
- Source commit in the development repository: `ee00d48f`

This shows every change:

```sh
git diff cebfd1ae V1.0.1-rc.10
```

For the publication, three files were added: `BUILD.md`, `NOTICE.md` and `.github/README.md`.
Every other file is the same to the byte as in `ee00d48f`, except `.gitignore`, where the lines for
local tools are left out. Datasheets, papers, and test and factory tools that the build does not use are not here.
