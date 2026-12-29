/* Per-gateway configuration from NVS namespace "gwcfg" (written by tools/make_gw_nvs.py,
 * same keys as the ESP-IDF firmware); missing keys fall back to gw_config.h defaults. */
#include <Arduino.h>
#include <Preferences.h>
#include <string.h>
#include <stdlib.h>
#include "esp_mac.h"
#include "gw_config.h"

static char *pref_str_or(Preferences &p, bool open, const char *key, const char *dflt)
{
    if (open && p.isKey(key)) {
        String s = p.getString(key, "");
        if (s.length() > 0) return strdup(s.c_str());
    }
    return dflt ? strdup(dflt) : NULL;
}

static void parse_uri(gw_config_t *cfg)
{
    const char *u = cfg->mqtt_uri;
    cfg->mqtt_tls = true;
    cfg->mqtt_port = 8883;
    if (strncmp(u, "mqtts://", 8) == 0) {
        u += 8;
    } else if (strncmp(u, "mqtt://", 7) == 0) {
        u += 7;
        cfg->mqtt_tls = false;
        cfg->mqtt_port = 1883;
    }
    size_t n = strcspn(u, ":/");
    if (n >= sizeof(cfg->mqtt_host)) n = sizeof(cfg->mqtt_host) - 1;
    memcpy(cfg->mqtt_host, u, n);
    cfg->mqtt_host[n] = '\0';
    if (u[n] == ':') cfg->mqtt_port = (uint16_t)atoi(u + n + 1);
}

void gw_config_load(gw_config_t *cfg)
{
    memset(cfg, 0, sizeof(*cfg));
    Preferences p;
    bool open = p.begin("gwcfg", true);
    if (!open) {
        Serial.println("[cfg] NVS namespace 'gwcfg' not found, using gw_config.h defaults");
    }

    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_ETH);
    char dflt_id[32];
    snprintf(dflt_id, sizeof(dflt_id), "gw-%02x%02x%02x%02x%02x%02x",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    cfg->gw_id      = pref_str_or(p, open, "gw_id", dflt_id);
    cfg->site       = pref_str_or(p, open, "site", GW_SITE);
    cfg->mqtt_uri   = pref_str_or(p, open, "mqtt_uri", GW_MQTT_URI);
    cfg->ntp_server = pref_str_or(p, open, "ntp", GW_NTP_SERVER);
    cfg->ca_pem     = pref_str_or(p, open, "ca", NULL);
    cfg->cert_pem   = pref_str_or(p, open, "cert", NULL);
    cfg->key_pem    = pref_str_or(p, open, "key", NULL);
    if (open) p.end();

    parse_uri(cfg);
    snprintf(cfg->topic_tags, sizeof(cfg->topic_tags), "rtls/%s/gw/%s/tags", cfg->site, cfg->gw_id);
    snprintf(cfg->topic_status, sizeof(cfg->topic_status), "rtls/%s/gw/%s/status", cfg->site, cfg->gw_id);
    snprintf(cfg->topic_cmd, sizeof(cfg->topic_cmd), "rtls/%s/gw/%s/cmd", cfg->site, cfg->gw_id);
    snprintf(cfg->topic_cmd_all, sizeof(cfg->topic_cmd_all), "rtls/%s/gw/all/cmd", cfg->site);

    Serial.printf("[cfg] gw_id=%s site=%s broker=%s:%u tls=%d client_cert=%s\n", cfg->gw_id, cfg->site,
                  cfg->mqtt_host, cfg->mqtt_port, cfg->mqtt_tls, cfg->cert_pem ? "yes" : "NO");
    if (cfg->mqtt_tls && (!cfg->ca_pem || !cfg->cert_pem || !cfg->key_pem)) {
        Serial.println("[cfg] ERROR: mqtts URI but CA/cert/key missing in NVS - connection will fail");
    }
}
