"""Verifies the C-generated advertising vector against the server's Python implementation."""
import sys

from app.payload import build_adv, verify_mac

vec = bytes.fromhex(sys.argv[1])
key = bytes(range(0x10, 0x20))
expected = build_adv(key, 0xFFFF, 0x0A1B2C3D, 123456, 3870, 0x04)
assert vec == expected, f"\nC : {vec.hex()}\nPy: {expected.hex()}"
assert verify_mac(key, 0xFFFF, 1, 0x0A1B2C3D, 123456, vec[18], vec[19], vec[20:24].hex())
assert not verify_mac(key, 0xFFFF, 1, 0x0A1B2C3D, 123457, vec[18], vec[19], vec[20:24].hex())
print("C <-> Python payload/HMAC vector MATCH:", vec.hex())
