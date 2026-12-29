/* Per-tag summary table for one batch window (pure C, no RTOS; host-testable). */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "adv_parse.h"

#ifdef __cplusplus
extern "C" {
#endif

#define AGG_RSSI_SLOTS 8

typedef struct {
    uint32_t tag_id;
    uint8_t  used;
    uint8_t  ver;
    uint8_t  batt_raw;
    uint8_t  flags;
    uint8_t  mac[4];
    int8_t   rssi_max;
    int8_t   rssi[AGG_RSSI_SLOTS];   /* last AGG_RSSI_SLOTS readings (ring) */
    uint16_t count;                  /* advertising packets received in the window */
    uint32_t counter;                /* newest tag counter seen in the window      */
    int64_t  first_ms;
    int64_t  last_ms;
} agg_entry_t;

typedef struct {
    agg_entry_t *e;
    size_t cap;
    size_t used;
    uint32_t dropped;                /* packets dropped because the table was full */
} agg_table_t;

bool agg_table_init(agg_table_t *t, size_t cap);
void agg_table_clear(agg_table_t *t);
void agg_table_add(agg_table_t *t, const tag_adv_t *adv, int8_t rssi, int64_t now_ms);
int8_t agg_entry_median(const agg_entry_t *e);

/* Serialise entries [*cursor ...] into one JSON message of at most max_items tags.
 * Returns bytes written (0 when no entries remain, <0 if buf too small).
 * *cursor is advanced; call repeatedly until it returns 0. */
int agg_build_json(const agg_table_t *t, size_t *cursor, size_t max_items,
                   char *buf, size_t buflen, const char *gw_id, int64_t ts_ms,
                   uint32_t seq, uint32_t part, int win_s, bool time_ok);

#ifdef __cplusplus
}
#endif
