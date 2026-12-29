#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Decoded tag manufacturer data (see tag-firmware/main/payload.h). The gateway does not
 * hold tag keys: the MAC is forwarded and verified by the server. */
typedef struct {
    uint32_t tag_id;
    uint32_t counter;
    uint8_t  ver;
    uint8_t  batt_raw;
    uint8_t  flags;
    uint8_t  mac[4];
} tag_adv_t;

bool tag_adv_parse(const uint8_t *data, size_t len, uint16_t company_id, tag_adv_t *out);

#ifdef __cplusplus
}
#endif
