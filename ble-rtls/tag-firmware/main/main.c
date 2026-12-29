/*
 * ESP32-C3 machine location tag – beacon firmware (handoff Rev. 2, §4.2)
 *
 * Cycle: timer wake from deep sleep -> minimal init -> 1 burst of N non-connectable
 * legacy advertising events (all 3 primary channels each) -> battery measurement
 * (loaded, right after TX) -> deep sleep.  No Wi-Fi stack is linked.
 */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_attr.h"
#include "nvs_flash.h"
#include "driver/gpio.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "sdkconfig.h"
#include "payload.h"
#include "tag_config.h"
#include "battery.h"
#include "prov.h"

#if !CONFIG_BT_NIMBLE_EXT_ADV
#error "CONFIG_BT_NIMBLE_EXT_ADV must be enabled (exact advertising-event count per burst)"
#endif

#define RTC_MAGIC 0x55544733u

typedef struct {
    uint32_t  magic;
    tag_cfg_t cfg;          /* cached NVS config (avoids NVS reads on every wake) */
    uint32_t  counter;      /* last transmitted counter                          */
    uint32_t  ctr_bound;    /* counters < ctr_bound are reserved in NVS           */
    uint16_t  batt_mv;      /* last measured voltage (0 = unknown)                */
    uint8_t   batt_unloaded;/* batt_mv was measured without a preceding TX        */
    uint8_t   cold_pending; /* report COLD_BOOT flag in next packet               */
    uint32_t  wakes;
} rtc_state_t;

static RTC_DATA_ATTR rtc_state_t s_rtc;

static SemaphoreHandle_t s_adv_done;
static uint8_t s_adv[TAG_ADV_LEN];
static volatile int s_adv_rc;

/* ------------------------------------------------------------------------- */

static bool reg_input_active(void)
{
#if CONFIG_TAG_REG_GPIO >= 0
    gpio_config_t io = {
        .pin_bit_mask = 1ULL << CONFIG_TAG_REG_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = CONFIG_TAG_REG_ACTIVE_LOW ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = CONFIG_TAG_REG_ACTIVE_LOW ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io);
    vTaskDelay(pdMS_TO_TICKS(20));
    int active = 0;
    for (int i = 0; i < 5; i++) {   /* debounce: must be active for 5 x 10 ms */
        int lvl = gpio_get_level(CONFIG_TAG_REG_GPIO);
        active += (CONFIG_TAG_REG_ACTIVE_LOW ? (lvl == 0) : (lvl == 1));
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    /* Remove the pull so it does not draw current through a closed switch in sleep */
    gpio_set_pull_mode(CONFIG_TAG_REG_GPIO, GPIO_FLOATING);
    return active == 5;
#else
    return false;
#endif
}

static void boot_blink(void)
{
#if CONFIG_TAG_LED_GPIO >= 0
    gpio_reset_pin(CONFIG_TAG_LED_GPIO);
    gpio_set_direction(CONFIG_TAG_LED_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(CONFIG_TAG_LED_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(80));
    gpio_set_level(CONFIG_TAG_LED_GPIO, 0);
#endif
}

/* Cold boot (power-on, battery swap, reset, crash): reload config, skip the counter ahead. */
static void cold_boot_init(void)
{
    memset(&s_rtc, 0, sizeof(s_rtc));
    tag_cfg_load(&s_rtc.cfg);

    uint32_t stored = tag_ctr_bound_load();
    s_rtc.counter = stored - 1;                       /* next counter = stored bound */
    s_rtc.ctr_bound = stored + CONFIG_TAG_CTR_RESERVE;
    tag_ctr_bound_save(s_rtc.ctr_bound);              /* reserve before first use    */
    s_rtc.cold_pending = 1;
    s_rtc.magic = RTC_MAGIC;
}

static uint32_t next_counter(void)
{
    uint32_t next = s_rtc.counter + 1;
    if (next >= s_rtc.ctr_bound) {
        s_rtc.ctr_bound = next + CONFIG_TAG_CTR_RESERVE;
        tag_ctr_bound_save(s_rtc.ctr_bound);
    }
    s_rtc.counter = next;
    return next;
}

static uint8_t battery_flags(void)
{
    uint8_t f = 0;
    if (s_rtc.batt_mv != 0) {
        if (s_rtc.batt_mv <= CONFIG_TAG_LOW_BATT_MV)  f |= TAG_FLAG_LOW_BATT;
        if (s_rtc.batt_mv <= CONFIG_TAG_CRIT_BATT_MV) f |= TAG_FLAG_CRIT_BATT;
        if (s_rtc.batt_unloaded)                      f |= TAG_FLAG_BATT_UNLOADED;
    }
    return f;
}

/* ------------------------------------------------------------------------- */

static int adv_event_cb(struct ble_gap_event *ev, void *arg)
{
    if (ev->type == BLE_GAP_EVENT_ADV_COMPLETE) {
        xSemaphoreGive(s_adv_done);
    }
    return 0;
}

static void on_sync(void)
{
    uint8_t own_addr_type;
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) rc = ble_hs_id_infer_auto(0, &own_addr_type);
    if (rc != 0) goto fail;

    struct ble_gap_ext_adv_params p;
    memset(&p, 0, sizeof(p));
    p.legacy_pdu = 1;                  /* ADV_NONCONN_IND, readable by BLE 4.x gateways */
    p.connectable = 0;
    p.scannable = 0;
    p.itvl_min = (CONFIG_TAG_ADV_ITVL_MS * 1000) / 625;
    p.itvl_max = ((CONFIG_TAG_ADV_ITVL_MS + 10) * 1000) / 625;
    p.channel_map = 0x07;              /* channels 37, 38, 39 */
    p.own_addr_type = own_addr_type;
    p.primary_phy = BLE_HCI_LE_PHY_1M;
    p.secondary_phy = BLE_HCI_LE_PHY_1M;
    p.tx_power = s_rtc.cfg.tx_power_dbm;
    p.sid = 0;

    rc = ble_gap_ext_adv_configure(0, &p, NULL, adv_event_cb, NULL);
    if (rc != 0) goto fail;

    struct os_mbuf *m = os_msys_get_pkthdr(sizeof(s_adv), 0);
    if (m == NULL) { rc = BLE_HS_ENOMEM; goto fail; }
    rc = os_mbuf_append(m, s_adv, sizeof(s_adv));
    if (rc != 0) { os_mbuf_free_chain(m); goto fail; }
    rc = ble_gap_ext_adv_set_data(0, m);           /* takes ownership of m */
    if (rc != 0) goto fail;

    /* duration 0 = no time limit; stop after CONFIG_TAG_ADV_EVENTS events */
    rc = ble_gap_ext_adv_start(0, 0, CONFIG_TAG_ADV_EVENTS);
    if (rc != 0) goto fail;
    return;

fail:
    s_adv_rc = rc;
    xSemaphoreGive(s_adv_done);
}

static void on_reset(int reason)
{
    (void)reason;
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void advertise_burst(void)
{
    s_adv_done = xSemaphoreCreateBinary();
    if (nimble_port_init() != ESP_OK) {
        return;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    nimble_port_freertos_init(host_task);

    /* N events x (interval + 10 ms random delay) is < 150 ms; 1.5 s is a safety net */
    xSemaphoreTake(s_adv_done, pdMS_TO_TICKS(1500));

    /* Loaded battery voltage, measured right after the TX burst (handoff §4.1) */
    if ((s_rtc.wakes % CONFIG_TAG_BATT_EVERY_N_WAKES) == 0 || s_rtc.batt_mv == 0) {
        uint16_t mv;
        if (battery_read_mv(&mv) == ESP_OK) {
            s_rtc.batt_mv = mv;
            s_rtc.batt_unloaded = 0;
        }
    }

    nimble_port_stop();
    nimble_port_deinit();
}

static void go_to_sleep(void)
{
    uint64_t interval_ms = (uint64_t)s_rtc.cfg.interval_s * 1000ULL;
    if (s_rtc.batt_mv != 0 && s_rtc.batt_mv <= CONFIG_TAG_CRIT_BATT_MV) {
        interval_ms *= CONFIG_TAG_CRIT_INTERVAL_MULT;     /* stretch the remaining charge */
    }
    /* +/- jitter de-correlates tags that were powered up together */
    uint64_t jitter = interval_ms * CONFIG_TAG_JITTER_PCT / 100;
    uint64_t sleep_ms = interval_ms - jitter + (jitter ? (esp_random() % (2 * jitter + 1)) : 0);

    esp_sleep_enable_timer_wakeup(sleep_ms * 1000ULL);
    esp_deep_sleep_start();
}

void app_main(void)
{
    bool from_deep_sleep = (esp_sleep_get_wakeup_cause() == ESP_SLEEP_WAKEUP_TIMER);

    /* NVS is needed for config, counter reservation and RF calibration data */
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        nvs_flash_init();
    }

    if (!from_deep_sleep || s_rtc.magic != RTC_MAGIC) {
        bool after_prov = prov_consume_skip_flag();
        cold_boot_init();
        if (!after_prov) {
            boot_blink();
        }
        /* first battery value: measured unloaded, before any TX */
        uint16_t mv;
        if (battery_read_mv(&mv) == ESP_OK) {
            s_rtc.batt_mv = mv;
            s_rtc.batt_unloaded = 1;
        }
        if (!after_prov && reg_input_active()) {
            prov_mode_run(&s_rtc.cfg, s_rtc.counter, s_rtc.batt_mv);   /* never returns */
        }
    }

    uint8_t flags = battery_flags();
    if (s_rtc.cold_pending) flags |= TAG_FLAG_COLD_BOOT;
    if (!s_rtc.cfg.provisioned) flags |= TAG_FLAG_UNPROVISIONED;

    uint32_t ctr = next_counter();
    if (tag_build_adv(s_adv, sizeof(s_adv), CONFIG_TAG_COMPANY_ID, s_rtc.cfg.tag_id, ctr,
                      s_rtc.batt_mv, flags, s_rtc.cfg.key) == TAG_ADV_LEN) {
        advertise_burst();
        if (s_adv_rc == 0) {
            s_rtc.cold_pending = 0;
        }
    }
    s_rtc.wakes++;
    go_to_sleep();
}
