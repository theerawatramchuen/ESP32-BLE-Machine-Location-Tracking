#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "payload.h"
#include "sdkconfig.h"

/* Kconfig bools are undefined when "n"; give them numeric values for use in expressions */
#ifndef CONFIG_TAG_VBAT_EN_ACTIVE_HIGH
#define CONFIG_TAG_VBAT_EN_ACTIVE_HIGH 0
#endif
#ifndef CONFIG_TAG_REG_ACTIVE_LOW
#define CONFIG_TAG_REG_ACTIVE_LOW 0
#endif
#ifndef CONFIG_TAG_PROV_REQUIRE_MITM
#define CONFIG_TAG_PROV_REQUIRE_MITM 0
#endif

typedef struct {
    uint32_t tag_id;
    uint8_t  key[TAG_KEY_LEN];
    uint16_t interval_s;
    int8_t   tx_power_dbm;
    uint8_t  provisioned;          /* 1 when a key has been injected */
} tag_cfg_t;

/* Loads config from NVS; missing values get defaults (tag ID from eFuse MAC). */
esp_err_t tag_cfg_load(tag_cfg_t *cfg);
esp_err_t tag_cfg_save(const tag_cfg_t *cfg);

/* Counter reservation ("high-water mark"): every counter < bound may have been used. */
uint32_t  tag_ctr_bound_load(void);
esp_err_t tag_ctr_bound_save(uint32_t bound);

uint16_t tag_cfg_clamp_interval(uint32_t s);
