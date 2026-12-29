#include <string.h>
#include "payload.h"
#include "mbedtls/md.h"

uint8_t tag_batt_encode(uint16_t mv)
{
    if (mv == 0) {
        return 0;                       /* unknown */
    }
    if (mv <= 2010) {
        return 1;
    }
    uint32_t raw = (uint32_t)(mv - 2000 + 5) / 10;  /* round to nearest 10 mV */
    return raw > 255 ? 255 : (uint8_t)raw;
}

uint16_t tag_batt_decode(uint8_t raw)
{
    return raw == 0 ? 0 : (uint16_t)(2000 + 10 * raw);
}

static void put_le16(uint8_t *p, uint16_t v) { p[0] = v & 0xFF; p[1] = v >> 8; }
static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = v & 0xFF; p[1] = (v >> 8) & 0xFF; p[2] = (v >> 16) & 0xFF; p[3] = (v >> 24) & 0xFF;
}

int tag_build_adv(uint8_t *out, size_t out_len, uint16_t company_id,
                  uint32_t tag_id, uint32_t counter, uint16_t batt_mv,
                  uint8_t flags, const uint8_t key[TAG_KEY_LEN])
{
    if (out == NULL || out_len < TAG_ADV_LEN || key == NULL) {
        return -1;
    }
    uint8_t *p = out;
    *p++ = 0x02; *p++ = 0x01; *p++ = 0x04;          /* Flags: BR/EDR not supported */
    *p++ = 1 + TAG_MFG_LEN;                         /* AD length                    */
    *p++ = 0xFF;                                    /* Manufacturer specific        */
    uint8_t *signed_start = p;
    put_le16(p, company_id); p += 2;
    *p++ = TAG_MAGIC0;
    *p++ = TAG_MAGIC1;
    *p++ = TAG_PAYLOAD_VER;
    put_le32(p, tag_id);  p += 4;
    put_le32(p, counter); p += 4;
    *p++ = tag_batt_encode(batt_mv);
    *p++ = flags;

    uint8_t digest[32];
    const mbedtls_md_info_t *md = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    if (md == NULL ||
        mbedtls_md_hmac(md, key, TAG_KEY_LEN, signed_start, TAG_SIGNED_LEN, digest) != 0) {
        return -2;
    }
    memcpy(p, digest, TAG_MAC_LEN);
    p += TAG_MAC_LEN;
    return (int)(p - out);
}
