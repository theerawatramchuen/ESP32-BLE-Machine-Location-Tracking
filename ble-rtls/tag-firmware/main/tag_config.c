#include <string.h>
#include "tag_config.h"
#include "nvs.h"
#include "esp_mac.h"
#include "sdkconfig.h"

#define NVS_NS "tag"

uint16_t tag_cfg_clamp_interval(uint32_t s)
{
    if (s < CONFIG_TAG_MIN_INTERVAL_S) s = CONFIG_TAG_MIN_INTERVAL_S;
    if (s > CONFIG_TAG_MAX_INTERVAL_S) s = CONFIG_TAG_MAX_INTERVAL_S;
    return (uint16_t)s;
}

static uint32_t default_tag_id(void)
{
    uint8_t mac[6] = {0};
    esp_efuse_mac_get_default(mac);
    return ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) | ((uint32_t)mac[4] << 8) | mac[5];
}

esp_err_t tag_cfg_load(tag_cfg_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    cfg->tag_id = default_tag_id();
    cfg->interval_s = CONFIG_TAG_DEFAULT_INTERVAL_S;
    cfg->tx_power_dbm = CONFIG_TAG_TX_POWER_DBM;

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;   /* never provisioned */
    }
    uint32_t u32;
    uint16_t u16;
    int8_t i8;
    uint8_t u8;
    if (nvs_get_u32(h, "tag_id", &u32) == ESP_OK) cfg->tag_id = u32;
    if (nvs_get_u16(h, "interval", &u16) == ESP_OK) cfg->interval_s = u16;
    if (nvs_get_i8(h, "txpwr", &i8) == ESP_OK) cfg->tx_power_dbm = i8;
    size_t klen = TAG_KEY_LEN;
    if (nvs_get_u8(h, "prov", &u8) == ESP_OK && u8 == 1 &&
        nvs_get_blob(h, "key", cfg->key, &klen) == ESP_OK && klen == TAG_KEY_LEN) {
        cfg->provisioned = 1;
    } else {
        memset(cfg->key, 0, sizeof(cfg->key));
    }
    nvs_close(h);
    cfg->interval_s = tag_cfg_clamp_interval(cfg->interval_s);
    return ESP_OK;
}

esp_err_t tag_cfg_save(const tag_cfg_t *cfg)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u32(h, "tag_id", cfg->tag_id);
    if (err == ESP_OK) err = nvs_set_u16(h, "interval", cfg->interval_s);
    if (err == ESP_OK) err = nvs_set_i8(h, "txpwr", cfg->tx_power_dbm);
    if (err == ESP_OK && cfg->provisioned) err = nvs_set_blob(h, "key", cfg->key, TAG_KEY_LEN);
    if (err == ESP_OK) err = nvs_set_u8(h, "prov", cfg->provisioned ? 1 : 0);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}

uint32_t tag_ctr_bound_load(void)
{
    nvs_handle_t h;
    uint32_t b = 1;   /* counter 0 is never transmitted */
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_u32(h, "ctr_bound", &b) != ESP_OK || b == 0) b = 1;
        nvs_close(h);
    }
    return b;
}

esp_err_t tag_ctr_bound_save(uint32_t bound)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) return err;
    err = nvs_set_u32(h, "ctr_bound", bound);
    if (err == ESP_OK) err = nvs_commit(h);
    nvs_close(h);
    return err;
}
