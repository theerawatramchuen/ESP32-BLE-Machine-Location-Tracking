/*
 * ESP32-C3 machine location tag - beacon firmware, Arduino port (handoff Rev. 2, §4.2)
 *
 * Board   : "ESP32C3 Dev Module" (arduino-esp32 core 3.x), ESP32-C3-MINI-1(U)-N4X
 * Library : NimBLE-Arduino 2.x (h2zero) - see README for the ext-adv build flag
 *
 * Cycle: timer wake from deep sleep -> setup() -> build signed payload -> NimBLE init ->
 *        1 burst of TAG_ADV_EVENTS non-connectable legacy advertising events (ch 37/38/39)
 *        -> battery measurement (loaded, right after TX) -> NimBLE deinit -> deep sleep.
 * loop() is never reached. No Wi-Fi is started.
 *
 * Over-the-air format is byte-identical to the ESP-IDF firmware (payload.c is shared).
 */
#include <Arduino.h>
#include <string.h>
#include "esp_sleep.h"
#include "esp_random.h"
#include "esp_attr.h"
#include "tag_config.h"
#include "tag_ble.h"
#include "payload.h"

#define RTC_MAGIC 0x55544733u

typedef struct {
    uint32_t  magic;
    tag_cfg_t cfg;           /* cached NVS config (no NVS reads on normal wakes)   */
    uint32_t  counter;       /* last transmitted counter                           */
    uint32_t  ctr_bound;     /* counters < ctr_bound are reserved in NVS           */
    uint16_t  batt_mv;       /* last measured voltage (0 = unknown)                */
    uint8_t   batt_unloaded; /* batt_mv measured without a preceding TX            */
    uint8_t   cold_pending;  /* report COLD_BOOT flag in next packet               */
    uint32_t  wakes;
} rtc_state_t;

static RTC_DATA_ATTR rtc_state_t s_rtc;
static uint8_t s_adv[TAG_ADV_LEN];

/* ------------------------------------------------------------------------- helpers */

static bool reg_input_active(void)
{
#if TAG_REG_GPIO >= 0
    pinMode(TAG_REG_GPIO, TAG_REG_ACTIVE_LOW ? INPUT_PULLUP : INPUT_PULLDOWN);
    delay(20);
    int active = 0;
    for (int i = 0; i < 5; i++) {               /* debounce: active for 5 x 10 ms */
        int lvl = digitalRead(TAG_REG_GPIO);
        active += TAG_REG_ACTIVE_LOW ? (lvl == LOW) : (lvl == HIGH);
        delay(10);
    }
    pinMode(TAG_REG_GPIO, INPUT);               /* remove pull: no current through a closed reed */
    return active == 5;
#else
    return false;
#endif
}

static void boot_blink(void)
{
#if TAG_LED_GPIO >= 0
    pinMode(TAG_LED_GPIO, OUTPUT);
    digitalWrite(TAG_LED_GPIO, HIGH);
    delay(80);
    digitalWrite(TAG_LED_GPIO, LOW);
#endif
}

/* Cold boot (power-on, battery swap, reset, crash): reload config, skip the counter ahead. */
static void cold_boot_init(void)
{
    memset(&s_rtc, 0, sizeof(s_rtc));
    tag_cfg_load(&s_rtc.cfg);

    uint32_t stored = tag_ctr_bound_load();
    s_rtc.counter = stored - 1;                     /* next counter = stored bound */
    s_rtc.ctr_bound = stored + TAG_CTR_RESERVE;
    tag_ctr_bound_save(s_rtc.ctr_bound);            /* reserve before first use    */
    s_rtc.cold_pending = 1;
    s_rtc.magic = RTC_MAGIC;
}

static uint32_t next_counter(void)
{
    uint32_t next = s_rtc.counter + 1;
    if (next >= s_rtc.ctr_bound) {
        s_rtc.ctr_bound = next + TAG_CTR_RESERVE;
        tag_ctr_bound_save(s_rtc.ctr_bound);
    }
    s_rtc.counter = next;
    return next;
}

static uint8_t battery_flags(void)
{
    uint8_t f = 0;
    if (s_rtc.batt_mv != 0) {
        if (s_rtc.batt_mv <= TAG_LOW_BATT_MV)  f |= TAG_FLAG_LOW_BATT;
        if (s_rtc.batt_mv <= TAG_CRIT_BATT_MV) f |= TAG_FLAG_CRIT_BATT;
        if (s_rtc.batt_unloaded)               f |= TAG_FLAG_BATT_UNLOADED;
    }
    return f;
}

/* ------------------------------------------------------------------------- BLE burst */

/* Returns true when the burst was handed to the controller and completed. */
static bool advertise_burst(void)
{
    bool ok = false;
    NimBLEDevice::init("");                         /* blocks until host/controller sync */
    NimBLEDevice::setPower(s_rtc.cfg.tx_power_dbm);

    /* units of 0.625 ms */
    const uint32_t itvl_min = (TAG_ADV_ITVL_MS * 1000UL) / 625;
    const uint32_t itvl_max = ((TAG_ADV_ITVL_MS + 10) * 1000UL) / 625;

#if TAG_HAVE_EXT_ADV
    /* Extended-advertising API with a legacy ADV_NONCONN_IND PDU and max_events, so the
     * controller sends exactly TAG_ADV_EVENTS events and stops by itself. */
    NimBLEExtAdvertisement ad(BLE_HCI_LE_PHY_1M, BLE_HCI_LE_PHY_1M);
    ad.setLegacyAdvertising(true);
    ad.setConnectable(false);
    ad.setScannable(false);
    ad.setMinInterval(itvl_min);
    ad.setMaxInterval(itvl_max);
    ad.setPrimaryChannels(true, true, true);
    ad.setTxPower(s_rtc.cfg.tx_power_dbm);
    ad.setData(s_adv, sizeof(s_adv));

    NimBLEExtAdvertising *adv = NimBLEDevice::getAdvertising();
    if (adv->setInstanceData(0, ad) && adv->start(0, 0, TAG_ADV_EVENTS)) {
        /* N x (interval + <=10 ms random delay) < 150 ms; 1.5 s is a safety net.
         * isActive() turns false on BLE_GAP_EVENT_ADV_COMPLETE (max_events reached). */
        uint32_t t0 = millis();
        while (adv->isActive(0) && millis() - t0 < 1500) {
            delay(2);
        }
        ok = !adv->isActive(0);
        if (!ok) adv->stop(0);
    }
#else
    /* Fallback: legacy advertising, time-limited. Event k is sent at
     * k*interval + sum(0..10 ms random), so stopping after (N-1)*(interval+10)+2 ms
     * guarantees N events; an (N+1)-th one is possible but rare. */
    NimBLEAdvertising *adv = NimBLEDevice::getAdvertising();
    NimBLEAdvertisementData data;
    data.addData(s_adv, sizeof(s_adv));
    adv->setAdvertisementData(data);
    adv->setConnectableMode(BLE_GAP_CONN_MODE_NON);
    adv->setDiscoverableMode(BLE_GAP_DISC_MODE_NON);     /* -> ADV_NONCONN_IND */
    adv->setMinInterval((uint16_t)itvl_min);
    adv->setMaxInterval((uint16_t)itvl_max);
    const uint32_t burst_ms = (TAG_ADV_EVENTS - 1) * (TAG_ADV_ITVL_MS + 10) + 2;
    if (adv->start(burst_ms)) {
        uint32_t t0 = millis();
        while (adv->isAdvertising() && millis() - t0 < 1500) {
            delay(2);
        }
        if (adv->isAdvertising()) adv->stop();
        ok = true;
    }
#endif

    /* Loaded battery voltage, measured right after the TX burst (handoff §4.1) */
    if ((s_rtc.wakes % TAG_BATT_EVERY_N_WAKES) == 0 || s_rtc.batt_mv == 0) {
        uint16_t mv;
        if (battery_read_mv(&mv)) {
            s_rtc.batt_mv = mv;
            s_rtc.batt_unloaded = 0;
        }
    }

    NimBLEDevice::deinit(true);
    return ok;
}

static void go_to_sleep(void)
{
    uint64_t interval_ms = (uint64_t)s_rtc.cfg.interval_s * 1000ULL;
    if (s_rtc.batt_mv != 0 && s_rtc.batt_mv <= TAG_CRIT_BATT_MV) {
        interval_ms *= TAG_CRIT_INTERVAL_MULT;      /* stretch the remaining charge */
    }
    /* +/- jitter de-correlates tags that were powered up together */
    uint64_t jitter = interval_ms * TAG_JITTER_PCT / 100;
    uint64_t sleep_ms = interval_ms - jitter + (jitter ? (esp_random() % (2 * jitter + 1)) : 0);

    TLOG("sleep %llu ms\n", (unsigned long long)sleep_ms);
#if TAG_DEBUG
    Serial.flush();
#endif
    esp_sleep_enable_timer_wakeup(sleep_ms * 1000ULL);
    esp_deep_sleep_start();
}

/* ------------------------------------------------------------------------- entry */

void setup()
{
#if TAG_DEBUG
    Serial.begin(115200);
#endif
    /* NVS is already initialised by the Arduino core (initArduino) */
    bool from_deep_sleep = (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER);

    if (!from_deep_sleep || s_rtc.magic != RTC_MAGIC) {
        bool after_prov = prov_consume_skip_flag();
        cold_boot_init();
        if (!after_prov) {
            boot_blink();
        }
        /* first battery value: measured unloaded, before any TX */
        uint16_t mv;
        if (battery_read_mv(&mv)) {
            s_rtc.batt_mv = mv;
            s_rtc.batt_unloaded = 1;
        }
        TLOG("cold boot id=%08lx prov=%u ctr=%lu bat=%u\n", (unsigned long)s_rtc.cfg.tag_id,
             s_rtc.cfg.provisioned, (unsigned long)s_rtc.counter, s_rtc.batt_mv);
        if (!after_prov && reg_input_active()) {
            prov_mode_run(&s_rtc.cfg, s_rtc.counter, s_rtc.batt_mv);   /* never returns */
        }
    }

    uint8_t flags = battery_flags();
    if (s_rtc.cold_pending) flags |= TAG_FLAG_COLD_BOOT;
    if (!s_rtc.cfg.provisioned) flags |= TAG_FLAG_UNPROVISIONED;

    uint32_t ctr = next_counter();
    if (tag_build_adv(s_adv, sizeof(s_adv), TAG_COMPANY_ID, s_rtc.cfg.tag_id, ctr,
                      s_rtc.batt_mv, flags, s_rtc.cfg.key) == TAG_ADV_LEN) {
        if (advertise_burst()) {
            s_rtc.cold_pending = 0;
        }
        TLOG("adv ctr=%lu flags=%02x\n", (unsigned long)ctr, flags);
    }
    s_rtc.wakes++;
    go_to_sleep();
}

void loop()
{
    /* never reached: setup() always ends in deep sleep or a restart */
}
