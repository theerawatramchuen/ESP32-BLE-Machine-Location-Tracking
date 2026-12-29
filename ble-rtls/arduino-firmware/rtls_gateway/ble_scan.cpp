/* Continuous passive BLE scan with NimBLE-Arduino 2.x, 100 % duty cycle, duplicates reported
 * (handoff §5). Every matching tag packet goes into the active aggregation table; the
 * publisher swaps tables every GW_BATCH_PERIOD_S. */
#include <Arduino.h>
#include <NimBLEDevice.h>
#include <sys/time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "ble_scan.h"
#include "adv_parse.h"

static agg_table_t s_tables[2];
static agg_table_t *s_active;
static SemaphoreHandle_t s_lock;
static uint16_t s_company;
static volatile uint32_t s_adv_reports, s_tag_reports, s_scan_restarts;

static int64_t now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static void scan_begin(void)
{
    NimBLEScan *scan = NimBLEDevice::getScan();
    scan->start(0, false, false);              /* 0 = scan forever */
}

class GwScanCallbacks : public NimBLEScanCallbacks {
    void onResult(const NimBLEAdvertisedDevice *dev) override
    {
        s_adv_reports++;
        const std::vector<uint8_t> &p = dev->getPayload();
        tag_adv_t t;
        if (tag_adv_parse(p.data(), p.size(), s_company, &t)) {
            s_tag_reports++;
            int64_t ts = now_ms();
            if (xSemaphoreTake(s_lock, pdMS_TO_TICKS(20)) == pdTRUE) {
                agg_table_add(s_active, &t, (int8_t)dev->getRSSI(), ts);
                xSemaphoreGive(s_lock);
            }
        }
    }
    void onScanEnd(const NimBLEScanResults &results, int reason) override
    {
        (void)results;
        (void)reason;
        scan_begin();                           /* never stay idle */
    }
};

bool ble_scan_start(uint16_t company_id, size_t table_cap)
{
    s_company = company_id;
    s_lock = xSemaphoreCreateMutex();
    if (!s_lock || !agg_table_init(&s_tables[0], table_cap) || !agg_table_init(&s_tables[1], table_cap)) {
        return false;
    }
    s_active = &s_tables[0];

    NimBLEDevice::init("");
    NimBLEScan *scan = NimBLEDevice::getScan();
    scan->setScanCallbacks(new GwScanCallbacks(), true);  /* wantDuplicates = true */
    scan->setActiveScan(false);                 /* passive */
    scan->setInterval(50);                      /* ms */
    scan->setWindow(50);                        /* window == interval -> 100 % duty cycle */
    scan->setDuplicateFilter(0);                /* controller reports every packet */
    scan->setMaxResults(0);                     /* callbacks only, nothing stored */
    scan_begin();
    return true;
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
    agg_table_clear(t);                         /* inactive table: only the publisher touches it */
}

void ble_scan_get_stats(ble_scan_stats_t *out)
{
    out->adv_reports = s_adv_reports;
    out->tag_reports = s_tag_reports;
    out->scan_restarts = s_scan_restarts;
}

void ble_scan_restart(void)
{
    s_scan_restarts++;
    NimBLEScan *scan = NimBLEDevice::getScan();
    scan->stop();
    scan_begin();
}
