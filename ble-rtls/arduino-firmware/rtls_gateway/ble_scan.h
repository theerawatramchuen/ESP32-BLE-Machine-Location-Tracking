#pragma once
#include <stdint.h>
#include <stddef.h>
#include "agg.h"

typedef struct {
    uint32_t adv_reports;     /* all advertising reports since boot */
    uint32_t tag_reports;     /* reports that matched the tag format */
    uint32_t scan_restarts;
} ble_scan_stats_t;

/* Continuous passive scan, 100 % duty cycle, duplicate filter off (handoff §5). */
bool ble_scan_start(uint16_t company_id, size_t table_cap);

/* Swap the active window table; returns the finished table (owned by the caller until
 * ble_scan_release() is called). */
agg_table_t *ble_scan_swap(void);
void ble_scan_release(agg_table_t *t);

void ble_scan_get_stats(ble_scan_stats_t *out);
void ble_scan_restart(void);
