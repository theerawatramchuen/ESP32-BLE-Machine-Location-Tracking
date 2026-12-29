/*
 * BLE Gateway - build-time configuration (Arduino port of the ESP-IDF Kconfig menu
 * "BLE Gateway") + runtime identity loaded from NVS.
 * Every value is guarded by #ifndef so PlatformIO build_flags (-D...) can override it.
 */
#pragma once
#include <stdint.h>

#define GW_FW_VERSION "2.0.0-arduino"

/* ---- board: 1 = Olimex ESP32-POE-ISO, 2 = WT32-ETH01, 3 = custom ----------------------- */
#ifndef GW_BOARD
#define GW_BOARD 1
#endif

#if GW_BOARD == 1          /* Olimex ESP32-POE-ISO: LAN8720 addr 0, PHY power GPIO12, 50 MHz out GPIO17 */
#define GW_ETH_PHY_ADDR   0
#define GW_ETH_POWER_GPIO 12
#define GW_ETH_CLK_MODE   ETH_CLOCK_GPIO17_OUT
#elif GW_BOARD == 2        /* WT32-ETH01: LAN8720 addr 1, PHY power GPIO16, 50 MHz clock in on GPIO0 */
#define GW_ETH_PHY_ADDR   1
#define GW_ETH_POWER_GPIO 16
#define GW_ETH_CLK_MODE   ETH_CLOCK_GPIO0_IN
#else                      /* custom board: set these with build flags */
#ifndef GW_ETH_PHY_ADDR
#define GW_ETH_PHY_ADDR   0
#endif
#ifndef GW_ETH_POWER_GPIO
#define GW_ETH_POWER_GPIO -1
#endif
#ifndef GW_ETH_CLK_MODE
#define GW_ETH_CLK_MODE   ETH_CLOCK_GPIO0_IN
#endif
#endif
#define GW_ETH_MDC_GPIO   23        /* SMI pins identical on both supported boards */
#define GW_ETH_MDIO_GPIO  18

/* ---- defaults used when NVS namespace "gwcfg" has no value ----------------------------- */
#ifndef GW_SITE
#define GW_SITE "site1"
#endif
#ifndef GW_MQTT_URI
#define GW_MQTT_URI "mqtts://rtls-mqtt.local:8883"
#endif
#ifndef GW_NTP_SERVER
#define GW_NTP_SERVER "pool.ntp.org"
#endif

/* ---- behaviour ------------------------------------------------------------------------ */
#ifndef GW_TAG_COMPANY_ID
#define GW_TAG_COMPANY_ID 0xFFFF    /* must match the tag firmware */
#endif
#ifndef GW_BATCH_PERIOD_S
#define GW_BATCH_PERIOD_S 10
#endif
#ifndef GW_HEARTBEAT_S
#define GW_HEARTBEAT_S 60
#endif
#ifndef GW_TAG_TABLE_SIZE
#define GW_TAG_TABLE_SIZE 1024      /* max distinct tags per batch window */
#endif
#ifndef GW_TAGS_PER_MESSAGE
#define GW_TAGS_PER_MESSAGE 50
#endif
#ifndef GW_SCAN_STALL_REBOOT_MIN
#define GW_SCAN_STALL_REBOOT_MIN 10
#endif
#ifndef GW_OTA_CONFIRM_S
#define GW_OTA_CONFIRM_S 600        /* new image must reach the broker within 10 min */
#endif
#ifndef GW_OTA_MAX_BOOTS
#define GW_OTA_MAX_BOOTS 3          /* ...and within 3 boots, else roll back */
#endif

#define GW_JSON_BUF_LEN 8192

/* ---- runtime identity ------------------------------------------------------------------ */
typedef struct {
    char *gw_id;        /* must equal the CN of the client certificate (MQTT ACL) */
    char *site;
    char *mqtt_uri;     /* mqtts://host:8883 (mqtt://host:1883 for bench tests only) */
    char *ca_pem;
    char *cert_pem;
    char *key_pem;
    char *ntp_server;
    char  mqtt_host[96];
    uint16_t mqtt_port;
    bool  mqtt_tls;
    char  topic_tags[96];
    char  topic_status[96];
    char  topic_cmd[96];
    char  topic_cmd_all[96];
} gw_config_t;

void gw_config_load(gw_config_t *cfg);
