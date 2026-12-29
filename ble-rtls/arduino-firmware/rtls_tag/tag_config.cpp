/* Tag configuration + counter high-water mark in NVS (Arduino Preferences).
 * Namespace and key names/types are identical to the ESP-IDF build:
 *   tag_id u32, interval u16, txpwr i8, prov u8, key blob[16], ctr_bound u32            */
#include <Arduino.h>
#include <Preferences.h>
#include <string.h>
#include "esp_mac.h"
#include "tag_config.h"

static const char *NVS_NS = "tag";

uint16_t tag_cfg_clamp_interval(uint32_t s)
{
    if (s < TAG_MIN_INTERVAL_S) s = TAG_MIN_INTERVAL_S;
    if (s > TAG_MAX_INTERVAL_S) s = TAG_MAX_INTERVAL_S;
    return (uint16_t)s;
}

static uint32_t default_tag_id(void)
{
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    return ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) | ((uint32_t)mac[4] << 8) | mac[5];
}

void tag_cfg_load(tag_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->tag_id = default_tag_id();
    cfg->interval_s = TAG_DEFAULT_INTERVAL_S;
    cfg->tx_power_dbm = TAG_TX_POWER_DBM;

    Preferences p;
    if (!p.begin(NVS_NS, true)) {          /* namespace absent: never provisioned */
        return;
    }
    if (p.isKey("tag_id"))   cfg->tag_id = p.getUInt("tag_id", cfg->tag_id);
    if (p.isKey("interval")) cfg->interval_s = p.getUShort("interval", cfg->interval_s);
    if (p.isKey("txpwr"))    cfg->tx_power_dbm = p.getChar("txpwr", cfg->tx_power_dbm);
    if (p.getUChar("prov", 0) == 1 &&
        p.getBytesLength("key") == TAG_KEY_LEN &&
        p.getBytes("key", cfg->key, TAG_KEY_LEN) == TAG_KEY_LEN) {
        cfg->provisioned = 1;
    } else {
        memset(cfg->key, 0, sizeof(cfg->key));
    }
    p.end();
    cfg->interval_s = tag_cfg_clamp_interval(cfg->interval_s);
}

bool tag_cfg_save(const tag_cfg_t *cfg)
{
    Preferences p;
    if (!p.begin(NVS_NS, false)) return false;
    bool ok = p.putUInt("tag_id", cfg->tag_id) == 4;
    ok = ok && p.putUShort("interval", cfg->interval_s) == 2;
    ok = ok && p.putChar("txpwr", cfg->tx_power_dbm) == 1;
    if (ok && cfg->provisioned) ok = p.putBytes("key", cfg->key, TAG_KEY_LEN) == TAG_KEY_LEN;
    ok = ok && p.putUChar("prov", cfg->provisioned ? 1 : 0) == 1;
    p.end();                                /* Preferences commits on every put */
    return ok;
}

uint32_t tag_ctr_bound_load(void)
{
    uint32_t b = 1;                         /* counter 0 is never transmitted */
    Preferences p;
    if (p.begin(NVS_NS, true)) {
        b = p.getUInt("ctr_bound", 1);
        p.end();
    }
    return b == 0 ? 1 : b;
}

bool tag_ctr_bound_save(uint32_t bound)
{
    Preferences p;
    if (!p.begin(NVS_NS, false)) return false;
    bool ok = p.putUInt("ctr_bound", bound) == 4;
    p.end();
    return ok;
}
