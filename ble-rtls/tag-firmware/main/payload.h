/*
 * Tag advertising payload (shared definition, see docs/PAYLOAD_SPEC.md)
 *
 * Legacy advertising PDU, non-connectable, 24 bytes total:
 *   [0..2]   AD Flags            02 01 04            (BR/EDR not supported)
 *   [3]      AD length           0x14 (20)
 *   [4]      AD type             0xFF (manufacturer specific)
 *   [5..6]   company ID          little-endian (default 0xFFFF = test/internal)
 *   [7..8]   magic               'U' 'T'
 *   [9]      payload version     0x01
 *   [10..13] tag ID              uint32 little-endian
 *   [14..17] counter             uint32 little-endian, monotonic
 *   [18]     battery             0 = unknown, else mV = 2000 + 10 * raw
 *   [19]     flags               TAG_FLAG_*
 *   [20..23] MAC                 first 4 bytes of HMAC-SHA256(key128, bytes[5..19])
 */
#pragma once

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define TAG_PAYLOAD_VER        0x01
#define TAG_MAGIC0             'U'
#define TAG_MAGIC1             'T'

#define TAG_FLAG_LOW_BATT      0x01  /* loaded voltage <= low threshold          */
#define TAG_FLAG_CRIT_BATT     0x02  /* loaded voltage <= critical threshold      */
#define TAG_FLAG_COLD_BOOT     0x04  /* first report after reset / battery swap   */
#define TAG_FLAG_UNPROVISIONED 0x08  /* no key injected yet (MAC uses zero key)   */
#define TAG_FLAG_BATT_UNLOADED 0x10  /* battery value measured before any TX      */

#define TAG_MFG_LEN            19    /* company..mac                               */
#define TAG_SIGNED_LEN         15    /* company..flags (HMAC input)                */
#define TAG_MAC_LEN            4
#define TAG_ADV_LEN            24    /* flags AD (3) + mfg AD header (2) + 19      */
#define TAG_KEY_LEN            16

uint8_t  tag_batt_encode(uint16_t mv);
uint16_t tag_batt_decode(uint8_t raw);

/* Builds the complete advertising data. Returns TAG_ADV_LEN or <0 on error. */
int tag_build_adv(uint8_t *out, size_t out_len, uint16_t company_id,
                  uint32_t tag_id, uint32_t counter, uint16_t batt_mv,
                  uint8_t flags, const uint8_t key[TAG_KEY_LEN]);

#ifdef __cplusplus
}
#endif
