/*
 * BLE -> MQTT/TLS gateway for ESP32 + Ethernet (Olimex ESP32-POE-ISO / WT32-ETH01)
 * Handoff Rev. 2 §5: continuous passive scan, per-tag batched summaries every 10 s,
 * NTP, heartbeat every 60 s, OTA with rollback.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <inttypes.h>
#include <sys/time.h>
#include <time.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_system.h"
#include "esp_log.h"
#include "esp_event.h"
#include "esp_netif.h"
#include "esp_netif_sntp.h"
#include "esp_timer.h"
#include "esp_app_desc.h"
#include "esp_ota_ops.h"
#include "esp_https_ota.h"
#include "esp_http_client.h"
#include "nvs_flash.h"
#include "soc/soc_caps.h"
#if SOC_TEMP_SENSOR_SUPPORTED
#include "driver/temperature_sensor.h"
#endif
#include "sdkconfig.h"
#include "gw_config.h"
#include "eth.h"
#include "ble_scan.h"
#include "mqtt_link.h"

static const char *TAG = "gw";

static gw_config_t s_cfg;
static QueueHandle_t s_cmdq;
static uint32_t s_seq;
static uint32_t s_tags_last_win;
static uint32_t s_dropped_total;
static char *s_json;                     /* publish buffer */
#define JSON_BUF_LEN   8192
#define TAGS_PER_MSG   CONFIG_GW_TAGS_PER_MESSAGE

#if SOC_TEMP_SENSOR_SUPPORTED
static temperature_sensor_handle_t s_temp;
#endif

static bool time_ok(void)
{
    return time(NULL) > 1700000000;      /* NTP synchronised */
}

static int64_t now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

/* ------------------------------------------------------------ batch publisher */
static void publisher_task(void *arg)
{
    TickType_t last = xTaskGetTickCount();
    for (;;) {
        vTaskDelayUntil(&last, pdMS_TO_TICKS(CONFIG_GW_BATCH_PERIOD_S * 1000));
        agg_table_t *t = ble_scan_swap();
        s_tags_last_win = (uint32_t)t->used;
        s_dropped_total += t->dropped;
        if (t->used > 0 && mqtt_link_connected()) {
            size_t cursor = 0;
            uint32_t part = 0;
            int64_t ts = now_ms();
            for (;;) {
                int n = agg_build_json(t, &cursor, TAGS_PER_MSG, s_json, JSON_BUF_LEN, s_cfg.gw_id,
                                       ts, s_seq, part, CONFIG_GW_BATCH_PERIOD_S, time_ok());
                if (n <= 0) break;
                /* QoS 0: a lost batch is covered by the 5-min location window */
                mqtt_link_publish(s_cfg.topic_tags, s_json, n, 0, false);
                part++;
            }
        }
        s_seq++;
        ble_scan_release(t);
    }
}

/* ------------------------------------------------------------ heartbeat */
static void publish_heartbeat(void)
{
    char ip[16];
    char temp[16] = "null";
    ble_scan_stats_t st;
    ble_scan_get_stats(&st);
    eth_get_ip_str(ip, sizeof(ip));
#if SOC_TEMP_SENSOR_SUPPORTED
    float c;
    if (s_temp && temperature_sensor_get_celsius(s_temp, &c) == ESP_OK) {
        snprintf(temp, sizeof(temp), "%.1f", c);
    }
#endif
    char buf[512];
    int n = snprintf(buf, sizeof(buf),
        "{\"v\":1,\"gw\":\"%s\",\"online\":true,\"ts\":%" PRId64 ",\"ts_ok\":%s,"
        "\"uptime_s\":%" PRId64 ",\"fw\":\"%s\",\"ip\":\"%s\",\"adv_reports\":%" PRIu32 ","
        "\"tag_reports\":%" PRIu32 ",\"tags_last_win\":%" PRIu32 ",\"dropped\":%" PRIu32 ","
        "\"scan_restarts\":%" PRIu32 ",\"mqtt_reconnects\":%" PRIu32 ",\"heap\":%" PRIu32 ","
        "\"min_heap\":%" PRIu32 ",\"temp_c\":%s}",
        s_cfg.gw_id, now_ms(), time_ok() ? "true" : "false",
        esp_timer_get_time() / 1000000, esp_app_get_description()->version, ip,
        st.adv_reports, st.tag_reports, s_tags_last_win, s_dropped_total, st.scan_restarts,
        mqtt_link_reconnects(), esp_get_free_heap_size(), esp_get_minimum_free_heap_size(), temp);
    if (n > 0 && n < (int)sizeof(buf)) {
        mqtt_link_publish(s_cfg.topic_status, buf, n, 1, true);
    }
}

static void publish_event(const char *event, const char *detail)
{
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "{\"v\":1,\"gw\":\"%s\",\"online\":true,\"event\":\"%s\","
                     "\"detail\":\"%s\",\"ts\":%" PRId64 "}", s_cfg.gw_id, event, detail, now_ms());
    if (n > 0 && n < (int)sizeof(buf)) {
        mqtt_link_publish(s_cfg.topic_status, buf, n, 1, false);
    }
}

/* ------------------------------------------------------------ OTA */
static void do_ota(const char *url)
{
    ESP_LOGI(TAG, "OTA from %s", url);
    publish_event("ota_start", "");
    esp_http_client_config_t http = {
        .url = url,
        .cert_pem = s_cfg.ca_pem,
        .client_cert_pem = s_cfg.cert_pem,
        .client_key_pem = s_cfg.key_pem,
        .timeout_ms = 30000,
        .keep_alive_enable = true,
    };
    esp_https_ota_config_t ota = { .http_config = &http };
    esp_err_t err = esp_https_ota(&ota);
    if (err == ESP_OK) {
        publish_event("ota_ok", "rebooting");
        vTaskDelay(pdMS_TO_TICKS(1000));
        esp_restart();
    }
    ESP_LOGE(TAG, "OTA failed: %s", esp_err_to_name(err));
    publish_event("ota_failed", esp_err_to_name(err));
}

static void cmd_task(void *arg)
{
    gw_cmd_t c;
    TickType_t last_hb = 0;
    for (;;) {
        bool got = xQueueReceive(s_cmdq, &c, pdMS_TO_TICKS(1000)) == pdTRUE;
        if (got && c.type == GW_CMD_OTA) {
            do_ota(c.url);
        } else if (got && c.type == GW_CMD_REBOOT) {
            publish_event("reboot", "command");
            vTaskDelay(pdMS_TO_TICKS(500));
            esp_restart();
        }
        TickType_t now = xTaskGetTickCount();
        if ((got && c.type == GW_CMD_HEARTBEAT) ||
            now - last_hb >= pdMS_TO_TICKS(CONFIG_GW_HEARTBEAT_S * 1000)) {
            last_hb = now;
            if (mqtt_link_connected()) publish_heartbeat();
        }
    }
}

/* ------------------------------------------------------------ health monitor */
static void monitor_task(void *arg)
{
    uint32_t last_reports = 0;
    int silent_min = 0;
    int64_t boot_s = esp_timer_get_time() / 1000000;
    const esp_partition_t *running = esp_ota_get_running_partition();

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(60000));
        ble_scan_stats_t st;
        ble_scan_get_stats(&st);
        if (st.adv_reports == last_reports) {
            /* no advertising heard at all for a minute: scan probably stalled */
            silent_min++;
            ESP_LOGW(TAG, "no BLE reports for %d min, restarting scan", silent_min);
            ble_scan_restart();
            if (silent_min >= CONFIG_GW_SCAN_STALL_REBOOT_MIN) {
                esp_restart();
            }
        } else {
            silent_min = 0;
        }
        last_reports = st.adv_reports;

        /* new image that never reached the broker -> roll back */
        esp_ota_img_states_t ota_state;
        if (esp_ota_get_state_partition(running, &ota_state) == ESP_OK &&
            ota_state == ESP_OTA_IMG_PENDING_VERIFY &&
            esp_timer_get_time() / 1000000 - boot_s > 600) {
            ESP_LOGE(TAG, "new firmware not confirmed in 10 min, rolling back");
            esp_ota_mark_app_invalid_rollback_and_reboot();
        }
    }
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ESP_ERROR_CHECK(nvs_flash_init());
    }
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    gw_config_load(&s_cfg);

    s_json = malloc(JSON_BUF_LEN);
    s_cmdq = xQueueCreate(4, sizeof(gw_cmd_t));
    configASSERT(s_json && s_cmdq);

#if SOC_TEMP_SENSOR_SUPPORTED
    temperature_sensor_config_t tcfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
    if (temperature_sensor_install(&tcfg, &s_temp) == ESP_OK) temperature_sensor_enable(s_temp);
#endif

    ESP_ERROR_CHECK(ble_scan_start(CONFIG_GW_TAG_COMPANY_ID, CONFIG_GW_TAG_TABLE_SIZE));
    ESP_ERROR_CHECK(eth_start(s_cfg.gw_id));

    ESP_LOGI(TAG, "waiting for IP...");
    eth_wait_ip(-1);

    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG(s_cfg.ntp_server);
    esp_netif_sntp_init(&sntp);
    esp_netif_sntp_sync_wait(pdMS_TO_TICKS(10000));   /* continue anyway; server corrects time */

    ESP_ERROR_CHECK(mqtt_link_start(&s_cfg, s_cmdq));

    xTaskCreate(publisher_task, "publisher", 6144, NULL, 5, NULL);
    xTaskCreate(cmd_task, "cmd", 8192, NULL, 4, NULL);
    xTaskCreate(monitor_task, "monitor", 4096, NULL, 3, NULL);
}
