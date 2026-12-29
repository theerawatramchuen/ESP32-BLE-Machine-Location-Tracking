#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include "agg.h"

bool agg_table_init(agg_table_t *t, size_t cap)
{
    t->e = calloc(cap, sizeof(agg_entry_t));
    t->cap = t->e ? cap : 0;
    t->used = 0;
    t->dropped = 0;
    return t->e != NULL;
}

void agg_table_clear(agg_table_t *t)
{
    if (t->e) memset(t->e, 0, t->cap * sizeof(agg_entry_t));
    t->used = 0;
    t->dropped = 0;
}

static size_t slot_of(uint32_t id, size_t cap)
{
    return (size_t)((id * 2654435761u) % cap);    /* Knuth multiplicative hash */
}

void agg_table_add(agg_table_t *t, const tag_adv_t *adv, int8_t rssi, int64_t now_ms)
{
    if (t->cap == 0) return;
    size_t i = slot_of(adv->tag_id, t->cap);
    for (size_t probe = 0; probe < t->cap; probe++, i = (i + 1) % t->cap) {
        agg_entry_t *e = &t->e[i];
        if (e->used && e->tag_id == adv->tag_id) {
            e->rssi[e->count % AGG_RSSI_SLOTS] = rssi;
            if (e->count < UINT16_MAX) e->count++;
            if (rssi > e->rssi_max) e->rssi_max = rssi;
            e->last_ms = now_ms;
            /* keep fields of the newest packet (signed compare tolerates wrap) */
            if ((int32_t)(adv->counter - e->counter) > 0) {
                e->counter = adv->counter;
                e->batt_raw = adv->batt_raw;
                e->flags = adv->flags;
                e->ver = adv->ver;
                memcpy(e->mac, adv->mac, 4);
            }
            return;
        }
        if (!e->used) {
            if (t->used * 10 >= t->cap * 9) {      /* keep 10 % free for probing */
                t->dropped++;
                return;
            }
            memset(e, 0, sizeof(*e));
            e->used = 1;
            e->tag_id = adv->tag_id;
            e->ver = adv->ver;
            e->counter = adv->counter;
            e->batt_raw = adv->batt_raw;
            e->flags = adv->flags;
            memcpy(e->mac, adv->mac, 4);
            e->rssi[0] = rssi;
            e->rssi_max = rssi;
            e->count = 1;
            e->first_ms = now_ms;
            e->last_ms = now_ms;
            t->used++;
            return;
        }
    }
    t->dropped++;
}

int8_t agg_entry_median(const agg_entry_t *e)
{
    int n = e->count < AGG_RSSI_SLOTS ? e->count : AGG_RSSI_SLOTS;
    int8_t v[AGG_RSSI_SLOTS];
    memcpy(v, e->rssi, (size_t)n);
    for (int i = 1; i < n; i++) {                   /* insertion sort, n <= 8 */
        int8_t x = v[i];
        int j = i - 1;
        while (j >= 0 && v[j] > x) { v[j + 1] = v[j]; j--; }
        v[j + 1] = x;
    }
    if (n == 0) return -127;
    if (n & 1) return v[n / 2];
    return (int8_t)((v[n / 2 - 1] + v[n / 2]) / 2);
}

int agg_build_json(const agg_table_t *t, size_t *cursor, size_t max_items,
                   char *buf, size_t buflen, const char *gw_id, int64_t ts_ms,
                   uint32_t seq, uint32_t part, int win_s, bool time_ok)
{
    size_t i = *cursor;
    while (i < t->cap && !t->e[i].used) i++;
    if (i >= t->cap) {
        *cursor = i;
        return 0;
    }
    int n = snprintf(buf, buflen,
                     "{\"v\":1,\"gw\":\"%s\",\"ts\":%" PRId64 ",\"ts_ok\":%s,\"seq\":%" PRIu32
                     ",\"part\":%" PRIu32 ",\"win\":%d,\"dropped\":%" PRIu32 ",\"tags\":[",
                     gw_id, ts_ms, time_ok ? "true" : "false", seq, part, win_s, t->dropped);
    if (n < 0 || (size_t)n >= buflen) return -1;
    size_t pos = (size_t)n;
    size_t items = 0;
    for (; i < t->cap && items < max_items; i++) {
        const agg_entry_t *e = &t->e[i];
        if (!e->used) continue;
        n = snprintf(buf + pos, buflen - pos,
                     "%s{\"id\":\"%08" PRIx32 "\",\"n\":%u,\"rmax\":%d,\"rmed\":%d,"
                     "\"t0\":%" PRId64 ",\"t1\":%" PRId64 ",\"ctr\":%" PRIu32 ",\"bat\":%u,"
                     "\"fl\":%u,\"ver\":%u,\"mac\":\"%02x%02x%02x%02x\"}",
                     items ? "," : "", e->tag_id, e->count, e->rssi_max, agg_entry_median(e),
                     e->first_ms, e->last_ms, e->counter, e->batt_raw, e->flags, e->ver,
                     e->mac[0], e->mac[1], e->mac[2], e->mac[3]);
        if (n < 0 || pos + (size_t)n + 3 >= buflen) {
            if (items == 0) return -1;
            break;                                 /* continue in next part */
        }
        pos += (size_t)n;
        items++;
    }
    buf[pos++] = ']';
    buf[pos++] = '}';
    buf[pos] = '\0';
    *cursor = i;
    return (int)pos;
}
