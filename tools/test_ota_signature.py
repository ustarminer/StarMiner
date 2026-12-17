from cryptography.hazmat.primitives.asymmetric import ec
from cryptography.exceptions import InvalidSignature
from sign_ota import sign, verify, public_hex

key = ec.generate_private_key(ec.SECP256R1())
other = ec.generate_private_key(ec.SECP256R1())
data = b"StarMiner signature test"
signed = sign(data, key, public_hex(key.public_key()))
verify(signed,key.public_key())
for image, signer in [(signed, other),(b"X"+signed[1:],key),(signed[:-1], key)]:
    try:
        verify(image,signer.public_key())
    except InvalidSignature:
        continue
    raise AssertionError("Invalid image accepted")
try:
    sign(data, other, public_hex(key.public_key()))
except ValueError:
    print("Signing tests passed")
else:
    raise AssertionError("Wrong pin accepted")
