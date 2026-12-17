"""Pin a P-256 public key, then append a raw ECDSA signature to a release."""
import os
import re
import sys
from pathlib import Path
from cryptography.hazmat.primitives import hashes, serialization as ser
from cryptography.hazmat.primitives.asymmetric import ec, utils

HEADER = Path("main/ota_trust.h")
PATTERN = r'(?m)^#define OTA_PUBLIC_HEX "([0-9a-f]*)"$'


def public_hex(public):
    if not isinstance(public, ec.EllipticCurvePublicKey) or not isinstance(public.curve, ec.SECP256R1):
        raise ValueError("Expected a P-256 key")
    return public.public_bytes(ser.Encoding.X962, ser.PublicFormat.UncompressedPoint).hex()


def sign(data, key, pin):
    if public_hex(key.public_key()) != pin:
        raise ValueError("Signing key does not match the firmware pin")
    r, s = utils.decode_dss_signature(key.sign(data, ec.ECDSA(hashes.SHA256())))
    return data + r.to_bytes(32, "big") + s.to_bytes(32, "big")


def verify(data, public):
    sig = utils.encode_dss_signature(int.from_bytes(data[-64:-32],"big"), int.from_bytes(data[-32:],"big"))
    public.verify(sig, data[:-64], ec.ECDSA(hashes.SHA256()))


if __name__ == "__main__":
    text = HEADER.read_text()
    pin = re.search(PATTERN, text)[1]
    if sys.argv[1] == "pin":
        raw = public_hex(ser.load_pem_public_key(Path(sys.argv[2]).read_bytes()))
        HEADER.write_text(re.sub(PATTERN, f'#define OTA_PUBLIC_HEX "{raw}"', text))
    elif sys.argv[1] == "sign":
        secret = os.environ.get("OTA_SIGNING_KEY", "")
        if not pin and not secret:
            print("No OTA pin configured. Packaging an unsigned development image.")
            sys.exit(0)
        if not secret or not pin:
            raise SystemExit("Both key and public pin are required")
        image = Path(sys.argv[2])
        key = ser.load_pem_private_key(secret.encode(), None)
        data = sign(image.read_bytes(), key, pin)
        verify(data, key.public_key())
        if len(data)>4*1024*1024:
            raise ValueError("Signed image exceeds OTA slot")
        image.write_bytes(data)
    else:
        raise SystemExit("Expected pin PUBLIC.pem or sign IMAGE.bin")
