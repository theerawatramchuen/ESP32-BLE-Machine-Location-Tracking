#include <string.h>
#include "adv_parse.h"

#define MFG_MIN_LEN 19   /* company(2) magic(2) ver(1) id(4) ctr(4) bat(1) flags(1) mac(4) */

static uint32_t le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

bool tag_adv_parse(const uint8_t *data, size_t len, uint16_t company_id, tag_adv_t *out)
{
    size_t i = 0;
    while (i < len) {
        uint8_t ad_len = data[i];
        if (ad_len == 0) {
            break;                                 /* early termination / padding */
        }
        if (i + 1 + ad_len > len) {
            return false;                          /* malformed */
        }
        uint8_t type = data[i + 1];
        const uint8_t *v = &data[i + 2];
        size_t vlen = ad_len - 1;
        if (type == 0xFF && vlen >= MFG_MIN_LEN) {
            uint16_t cid = (uint16_t)(v[0] | (v[1] << 8));
            if (cid == company_id && v[2] == 'U' && v[3] == 'T' && v[4] == 0x01) {
                out->ver = v[4];
                out->tag_id = le32(&v[5]);
                out->counter = le32(&v[9]);
                out->batt_raw = v[13];
                out->flags = v[14];
                memcpy(out->mac, &v[15], 4);
                return true;
            }
        }
        i += 1 + ad_len;
    }
    return false;
}
