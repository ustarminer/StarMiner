# Reporting a security problem

This page is about the Ustarminer firmware in this repository and about its cloud service.

**Please write to support@ustarminer.com, and not in a public issue or pull request.** So the problem can be mended before everybody reads about it.

## What to write

- **Which firmware is it?** The version, for example `V1.0.1-rc.17-cloud.2`, and the hardware ID of the board, for example `601a-2`. `http://<device-ip>/api/system/info` gives both, as `version` and `boardVersion`.
- **Where is it?** The web interface, the local service on port 10800, Bluetooth, the update, `main/cloud/`, or the cloud service itself. If you know the file and the line, even better.
- **What can somebody do with it?** And from where: from the same room, from the home network, or from the internet? With the cloud on, or off, too?
- **How can we see it?** The steps, a short script, a log or a picture.

Please leave out passwords, keys and your payout address. And please try things on a miner that is yours.

## Is it in ESP-Miner?

This firmware is a modified [ESP-Miner](https://github.com/bitaxeorg/ESP-Miner). If the problem is in ESP-Miner itself, please report it to its maintainers at bitaxeorg: [Report a vulnerability](https://github.com/bitaxeorg/ESP-Miner/security/advisories/new). Please tell us, too, because this firmware carries that code. If you are not sure, write to us and say so.

The file `SECURITY.md` in the top folder is the text of ESP-Miner. It stays there as it came.
