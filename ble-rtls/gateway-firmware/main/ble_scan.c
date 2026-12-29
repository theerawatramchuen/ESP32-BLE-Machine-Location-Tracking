/* Continuous passive BLE scan, 100 % duty cycle, duplicate filter disabled (handoff §5) */
#include <string.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"
#include "esp_bt.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "ble_scan.h"

static const char *TAG = "ble_scan";

static agg_table_t s_tables[2];
static agg_table_t *s_active;
static SemaphoreHandle_t s_lock;
static uint16_t s_company;
static uint8_t s_own_addr_type;
static volatile ble_scan_stats_t s_stats;

static int64_t now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static int gap_event(struct ble_gap_event *ev, void *arg);

static void scan_begin(void)
{
    struct ble_gap_disc_params p;
    memset(&p, 0, sizeof(p));
    p.passive = 1;
    p.filter_duplicates = 0;
    p.itvl = 0x0050;           /* 50 ms */
    p.window = 0x0050;         /* 50 ms -> 100 % duty cycle */
    p.filter_policy = 0;
    p.limited = 0;
    int rc = ble_gap_disc(s_own_addr_type, BLE_HS_FOREVER, &p, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "ble_gap_disc rc=%d", rc);
    }
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_DISC: {
        s_stats.adv_reports++;
        tag_adv_t t;
        if (tag_adv_parse(ev->disc.data, ev->disc.length_data, s_company, &t)) {
            s_stats.tag_reports++;
            int64_t ts = now_ms();
            if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(20)) == pdTRUE) {
                agg_table_add(s_active, &t, ev->disc.rssi, ts);
                xSemaphoreGive(s_lock);
            }
        }
        return 0;
    }
    case BLE_GAP_EVENT_DISC_COMPLETE:
        scan_begin();
        return 0;
    default:
        return 0;
    }
}

static void on_sync(void)
{
    ble_hs_util_ensure_addr(0);
    ble_hs_id_infer_auto(0, &s_own_addr_type);
    scan_begin();
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset, reason=%d", reason);
}

static void host_task(void *param)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

esp_err_t ble_scan_start(uint16_t company_id, size_t table_cap)
{
    s_company = company_id;
    s_lock = xSemaphoreCreateMutex();
    if (!agg_table_init(&s_tables[0], table_cap) || !agg_table_init(&s_tables[1], table_cap)) {
        return ESP_ERR_NO_MEM;
    }
    s_active = &s_tables[0];

    esp_bt_controller_mem_release(ESP_BT_MODE_CLASSIC_BT);   /* BLE only */
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nimble_port_init: %s", esp_err_to_name(err));
        return err;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}

agg_table_t *ble_scan_swap(void)
{
    agg_table_t *done;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    done = s_active;
    s_active = (s_active == &s_tables[0]) ? &s_tables[1] : &s_tables[0];
    xSemaphoreGive(s_lock);
    return done;
}

void ble_scan_release(agg_table_t *t)
{
    agg_table_clear(t);   /* the inactive table is only touched by the publisher */
}

void ble_scan_get_stats(ble_scan_stats_t *out)
{
    out->adv_reports = s_stats.adv_reports;
    out->tag_reports = s_stats.tag_reports;
    out->scan_restarts = s_stats.scan_restarts;
}

void ble_scan_restart(void)
{
    s_stats.scan_restarts++;
    ble_gap_disc_cancel();
    scan_begin();
}
