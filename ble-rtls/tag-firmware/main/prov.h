#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "tag_config.h"

/* GATT service UUID base: 6a8b000N-7f2c-4d3e-9a10-5554414754ab
 *   N=1 service
 *   N=2 tag ID      (R/W, uint32 LE)
 *   N=3 key         (W,   16 bytes)            encrypted + authenticated write
 *   N=4 interval    (R/W, uint16 LE seconds)
 *   N=5 TX power    (R/W, int8 dBm)
 *   N=6 info        (R,   JSON text)
 *   N=7 commit      (W,   1 byte 0xA5 -> save and restart in beacon mode)
 */

/* True when called right after a provisioning restart; clears the flag. */
bool prov_consume_skip_flag(void);

/* Registration mode: connectable for CONFIG_TAG_REG_WINDOW_S seconds. Never returns. */
void prov_mode_run(const tag_cfg_t *cfg, uint32_t counter, uint16_t batt_mv);
