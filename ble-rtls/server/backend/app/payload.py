"""Tag payload verification (mirror of tag-firmware/main/payload.c)."""
from __future__ import annotations

import hashlib
import hmac
import struct

PAYLOAD_VER = 1
MAGIC = b"UT"

FLAG_LOW_BATT = 0x01
FLAG_CRIT_BATT = 0x02
FLAG_COLD_BOOT = 0x04
FLAG_UNPROVISIONED = 0x08
FLAG_BATT_UNLOADED = 0x10


def batt_decode(raw: int) -> int | None:
    """0 = unknown, else mV = 2000 + 10 * raw."""
    return None if raw == 0 else 2000 + 10 * raw


def signed_bytes(company_id: int, ver: int, tag_id: int, counter: int, batt_raw: int, flags: int) -> bytes:
    return struct.pack("<H2sBIIBB", company_id, MAGIC, ver, tag_id, counter, batt_raw, flags)


def compute_mac(key: bytes, company_id: int, ver: int, tag_id: int, counter: int,
                batt_raw: int, flags: int) -> bytes:
    msg = signed_bytes(company_id, ver, tag_id, counter, batt_raw, flags)
    return hmac.new(key, msg, hashlib.sha256).digest()[:4]


def verify_mac(key: bytes, company_id: int, ver: int, tag_id: int, counter: int,
               batt_raw: int, flags: int, mac_hex: str) -> bool:
    try:
        mac = bytes.fromhex(mac_hex)
    except ValueError:
        return False
    if len(mac) != 4 or len(key) != 16:
        return False
    return hmac.compare_digest(mac, compute_mac(key, company_id, ver, tag_id, counter, batt_raw, flags))


def build_adv(key: bytes, company_id: int, tag_id: int, counter: int, batt_mv: int | None,
              flags: int) -> bytes:
    """Full 24-byte advertising data (used by tests and the simulator)."""
    raw = 0 if not batt_mv else max(1, min(255, (batt_mv - 2000 + 5) // 10))
    signed = signed_bytes(company_id, PAYLOAD_VER, tag_id, counter, raw, flags)
    mac = hmac.new(key, signed, hashlib.sha256).digest()[:4]
    return bytes([0x02, 0x01, 0x04, 20, 0xFF]) + signed + mac
