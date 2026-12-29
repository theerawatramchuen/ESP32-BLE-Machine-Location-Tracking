#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "nvs.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "sdkconfig.h"
#include "gw_config.h"

static const char *TAG = "gw_config";

static char *nvs_str_or(nvs_handle_t h, bool open, const char *key, const char *dflt)
{
    size_t len = 0;
    if (open && nvs_get_str(h, key, NULL, &len) == ESP_OK && len > 1) {
        char *s = malloc(len);
        if (s && nvs_get_str(h, key, s, &len) == ESP_OK) {
            return s;
        }
        free(s);
    }
    return dflt ? strdup(dflt) : NULL;
}

esp_err_t gw_config_load(gw_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    nvs_handle_t h = 0;
    bool open = (nvs_open("gwcfg", NVS_READONLY, &h) == ESP_OK);
    if (!open) {
        ESP_LOGW(TAG, "NVS namespace 'gwcfg' not found, using Kconfig defaults");
    }

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_ETH);
    char dflt_id[32];
    snprintf(dflt_id, sizeof(dflt_id), "gw-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    cfg->gw_id      = nvs_str_or(h, open, "gw_id", dflt_id);
    cfg->site       = nvs_str_or(h, open, "site", CONFIG_GW_SITE);
    cfg->mqtt_uri   = nvs_str_or(h, open, "mqtt_uri", CONFIG_GW_MQTT_URI);
    cfg->ntp_server = nvs_str_or(h, open, "ntp", CONFIG_GW_NTP_SERVER);
    cfg->ca_pem     = nvs_str_or(h, open, "ca", NULL);
    cfg->cert_pem   = nvs_str_or(h, open, "cert", NULL);
    cfg->key_pem    = nvs_str_or(h, open, "key", NULL);
    if (open) nvs_close(h);

    snprintf(cfg->topic_tags, sizeof(cfg->topic_tags), "rtls/%s/gw/%s/tags", cfg->site, cfg->gw_id);
    snprintf(cfg->topic_status, sizeof(cfg->topic_status), "rtls/%s/gw/%s/status", cfg->site, cfg->gw_id);
    snprintf(cfg->topic_cmd, sizeof(cfg->topic_cmd), "rtls/%s/gw/%s/cmd", cfg->site, cfg->gw_id);
    snprintf(cfg->topic_cmd_all, sizeof(cfg->topic_cmd_all), "rtls/%s/gw/all/cmd", cfg->site);

    ESP_LOGI(TAG, "gw_id=%s site=%s uri=%s tls_client_cert=%s", cfg->gw_id, cfg->site,
             cfg->mqtt_uri, cfg->cert_pem ? "yes" : "NO");
    if (strncmp(cfg->mqtt_uri, "mqtts://", 8) == 0 && (!cfg->ca_pem || !cfg->cert_pem || !cfg->key_pem)) {
        ESP_LOGE(TAG, "mqtts URI but CA/cert/key missing in NVS - connection will fail");
    }
    return ESP_OK;
}
