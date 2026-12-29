#pragma once
#include "esp_err.h"

/* Per-gateway configuration. Loaded from NVS namespace "gwcfg" (flashed per gateway with
 * tools/make_gw_nvs.py); missing keys fall back to Kconfig defaults. */
typedef struct {
    char *gw_id;       /* must equal the CN of the client certificate (MQTT ACL)   */
    char *site;
    char *mqtt_uri;    /* mqtts://host:8883                                        */
    char *ca_pem;      /* broker / OTA server CA                                   */
    char *cert_pem;    /* client certificate                                       */
    char *key_pem;     /* client private key                                       */
    char *ntp_server;
    char topic_tags[96];
    char topic_status[96];
    char topic_cmd[96];
    char topic_cmd_all[96];
} gw_config_t;

esp_err_t gw_config_load(gw_config_t *cfg);
