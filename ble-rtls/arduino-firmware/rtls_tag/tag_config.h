/*
 * Machine BLE Tag - build-time configuration (Arduino port of the ESP-IDF Kconfig menu
 * "Machine BLE Tag"). Edit the values here, or override any of them with -D build flags
 * (PlatformIO build_flags). Every value is guarded by #ifndef so build flags win.
 */
#pragma once

#include <stdint.h>
#include "payload.h"

#define TAG_FW_VERSION "2.0.0-arduino"

/* ---- payload / identity ------------------------------------------------------------- */
#ifndef TAG_COMPANY_ID
#define TAG_COMPANY_ID 0xFFFF          /* 0xFFFF = test/internal. Use your Bluetooth SIG ID   */
#endif                                 /* (must match gateway + server .env)                 */

/* ---- timing ------------------------------------------------------------------------- */
#ifndef TAG_DEFAULT_INTERVAL_S
#define TAG_DEFAULT_INTERVAL_S 120     /* handoff §2: default 120 s                          */
#endif
#ifndef TAG_MIN_INTERVAL_S
#define TAG_MIN_INTERVAL_S 60          /* accepted range at provisioning                     */
#endif
#ifndef TAG_MAX_INTERVAL_S
#define TAG_MAX_INTERVAL_S 300
#endif
#ifndef TAG_ADV_EVENTS
#define TAG_ADV_EVENTS 3               /* advertising events per wake (ch 37/38/39 each)     */
#endif
#ifndef TAG_ADV_ITVL_MS
#define TAG_ADV_ITVL_MS 20             /* interval inside one burst, >= 20 ms                */
#endif
#ifndef TAG_TX_POWER_DBM
#define TAG_TX_POWER_DBM 9             /* default TX power (dBm)                             */
#endif
#ifndef TAG_JITTER_PCT
#define TAG_JITTER_PCT 5               /* +/- random sleep jitter (%)                        */
#endif
#ifndef TAG_CTR_RESERVE
#define TAG_CTR_RESERVE 64             /* counter values reserved per NVS write              */
#endif

/* ---- battery ------------------------------------------------------------------------ */
#ifndef TAG_LOW_BATT_MV
#define TAG_LOW_BATT_MV 3550           /* low-battery flag (loaded)                          */
#endif
#ifndef TAG_CRIT_BATT_MV
#define TAG_CRIT_BATT_MV 3450          /* critical: interval is stretched                    */
#endif
#ifndef TAG_CRIT_INTERVAL_MULT
#define TAG_CRIT_INTERVAL_MULT 3
#endif
#ifndef TAG_BATT_EVERY_N_WAKES
#define TAG_BATT_EVERY_N_WAKES 1
#endif
#ifndef TAG_VBAT_GPIO
#define TAG_VBAT_GPIO 3                /* ADC1 channel GPIO0..4 on ESP32-C3                  */
#endif
#ifndef TAG_VBAT_DIV_RATIO_X1000
#define TAG_VBAT_DIV_RATIO_X1000 2000  /* (Rtop+Rbottom)/Rbottom x 1000 (2 x 1 MOhm = 2000)   */
#endif
#ifndef TAG_VBAT_EN_GPIO
#define TAG_VBAT_EN_GPIO -1            /* -1 = always-connected high-value divider           */
#endif
#ifndef TAG_VBAT_EN_ACTIVE_HIGH
#define TAG_VBAT_EN_ACTIVE_HIGH 1
#endif
#ifndef TAG_VBAT_SETTLE_US
#define TAG_VBAT_SETTLE_US 1000
#endif

/* ---- registration / provisioning ---------------------------------------------------- */
#ifndef TAG_REG_GPIO
#define TAG_REG_GPIO 5                 /* reed switch / button, -1 = none. NOT GPIO9 (strap) */
#endif
#ifndef TAG_REG_ACTIVE_LOW
#define TAG_REG_ACTIVE_LOW 1           /* switch to GND, internal pull-up only during boot   */
#endif
#ifndef TAG_REG_WINDOW_S
#define TAG_REG_WINDOW_S 60
#endif
#ifndef TAG_PROV_REQUIRE_MITM
#define TAG_PROV_REQUIRE_MITM 1        /* LE Secure Connections + static passkey for writes  */
#endif
#ifndef TAG_PROV_PASSKEY
#define TAG_PROV_PASSKEY 246810        /* CHANGE per site / batch - treat as a secret        */
#endif
#ifndef TAG_LED_GPIO
#define TAG_LED_GPIO 10                /* -1 = none                                          */
#endif

/* ---- debug -------------------------------------------------------------------------- */
#ifndef TAG_DEBUG
#define TAG_DEBUG 0                    /* 1 = Serial logs (costs energy every wake!)         */
#endif

/* ------------------------------------------------------------------------------------- */
typedef struct {
    uint32_t tag_id;
    uint8_t  key[TAG_KEY_LEN];
    uint16_t interval_s;
    int8_t   tx_power_dbm;
    uint8_t  provisioned;          /* 1 when a key has been injected */
} tag_cfg_t;

/* NVS (namespace "tag", same keys/types as the ESP-IDF firmware -> config survives re-flash) */
void     tag_cfg_load(tag_cfg_t *cfg);
bool     tag_cfg_save(const tag_cfg_t *cfg);
uint32_t tag_ctr_bound_load(void);
bool     tag_ctr_bound_save(uint32_t bound);
uint16_t tag_cfg_clamp_interval(uint32_t s);

/* battery.cpp */
bool battery_read_mv(uint16_t *out_mv);

/* prov.cpp */
bool prov_consume_skip_flag(void);
void prov_mode_run(const tag_cfg_t *cfg, uint32_t counter, uint16_t batt_mv);   /* never returns */

#if TAG_DEBUG
#define TLOG(...) Serial.printf(__VA_ARGS__)
#else
#define TLOG(...) do { } while (0)
#endif
