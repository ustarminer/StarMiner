"""Check the ESP32-S3 application descriptor before packaging a GitHub OTA."""

import hashlib
from pathlib import Path
import re
import sys


def check_image(image, tag=None):
    if not 112 <= len(image) <= 4 * 1024 * 1024:
        raise ValueError("Invalid app size")
    if image[0] != 0xE9 or int.from_bytes(image[12:14], "little") != 9:
        raise ValueError("Expected an ESP32-S3 app")
    if image[32:36] != bytes.fromhex("3254cdab") or image[80:112].split(b"\0")[0] != b"esp-miner":
        raise ValueError("Unexpected application descriptor")
    if image[23] != 1 or hashlib.sha256(image[:-32]).digest() != image[-32:]:
        raise ValueError("Invalid ESP image SHA-256")
    version = image[48:80].split(b"\0")[0].decode("ascii")
    if tag is not None:
        if not re.fullmatch(r"v(0|[1-9][0-9]{0,5})(\.(0|[1-9][0-9]{0,5})){2}", tag) or tag != version:
            raise ValueError("Expected a stable tag matching the embedded version")
    print(f"ESP32-S3 esp-miner {version} ({len(image)} bytes)")
    print(f"SHA-256 {hashlib.sha256(image).hexdigest()}")


if __name__ == "__main__":
    check_image(Path("build/esp-miner.bin").read_bytes(), *sys.argv[1:])
