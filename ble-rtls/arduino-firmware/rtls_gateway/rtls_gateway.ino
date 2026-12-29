/*
 * BLE -> MQTT/TLS gateway, Arduino port (handoff Rev. 2 §5)
 *
 * Board     : "OLIMEX ESP32-PoE-ISO" or "ESP32 Dev Module" (WT32-ETH01), arduino-esp32 core 3.x
 * Libraries : NimBLE-Arduino 2.x (h2zero), PubSubClient 2.8+ (knolleary)
 * Partition : partitions.csv in this folder (2 x 1.875 MB OTA slots, 24 kB NVS @ 0x9000)
 *
 * Function  : continuous passive scan -> per-tag batched summaries every 10 s (QoS 0)
 *             -> rtls/<site>/gw/<gw_id>/tags; heartbeat every 60 s (retained) ->
 *             rtls/<site>/gw/<gw_id>/status, LWT {"online":false}; commands on
 *             rtls/<site>/gw/<gw_id|all>/cmd (ota / reboot / heartbeat); NTP; HTTPS OTA with
 *             client certificate and automatic rollback.
 * The JSON contract is byte-compatible with the ESP-IDF gateway (agg.c is shared).
 */
#include <Arduino.h>
#include <ETH.h>
#include <NetworkClientSecure.h>
#include <PubSubClient.h>
#include <HTTPUpdate.h>
#include <Preferences.h>
#include <time.h>
#include <sys/time.h>
#include "esp_ota_ops.h"
#include "esp_timer.h"
#include "soc/soc_caps.h"
#include "gw_config.h"
#include "ble_scan.h"
#include "json_min.h"

static gw_config_t s_cfg;
static NetworkClientSecure s_tls;
static NetworkClient s_plain;
static PubSubClient s_mqtt;
static char *s_json;

static volatile bool s_eth_ip;
static uint32_t s_seq;
static uint32_t s_tags_last_win;
static uint32_t s_dropped_total;
static uint32_t s_mqtt_reconnects;
static bool s_was_connected;

static uint32_t s_last_batch_ms, s_last_hb_ms, s_last_mqtt_try_ms, s_last_mon_ms;
static uint32_t s_mon_last_reports;
static int s_silent_min;

/* pending command from the MQTT callback (executed in loop(), outside the client) */
enum { CMD_NONE = 0, CMD_OTA, CMD_REBOOT, CMD_HEARTBEAT };
static int s_cmd = CMD_NONE;
static char s_cmd_url[256];

/* OTA state (application-level rollback, independent of the core's bootloader options) */
static bool s_ota_pending;

/* Arduino core hook: do not auto-confirm a new OTA image at boot; we confirm it after the
 * first successful broker connection (effective when the bootloader has rollback enabled). */
extern "C" bool verifyRollbackLater() { return true; }

/* ------------------------------------------------------------------------- utils */

static bool time_ok(void) { return time(NULL) > 1700000000; }

static int64_t now_ms(void)
{
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (int64_t)tv.tv_sec * 1000 + tv.tv_usec / 1000;
}

static bool mqtt_publish(const char *topic, const char *data, size_t len, bool retain)
{
    if (!s_mqtt.connected()) return false;
    return s_mqtt.publish(topic, (const uint8_t *)data, (unsigned int)len, retain);
}

/* ------------------------------------------------------------------------- Ethernet */

static void on_net_event(arduino_event_id_t event, arduino_event_info_t info)
{
    (void)info;
    switch (event) {
    case ARDUINO_EVENT_ETH_START:
        ETH.setHostname(s_cfg.gw_id);
        break;
    case ARDUINO_EVENT_ETH_CONNECTED:
        Serial.println("[eth] link up");
        break;
    case ARDUINO_EVENT_ETH_GOT_IP:
        Serial.printf("[eth] IP %s\n", ETH.localIP().toString().c_str());
        s_eth_ip = true;
        break;
    case ARDUINO_EVENT_ETH_LOST_IP:
    case ARDUINO_EVENT_ETH_DISCONNECTED:
        Serial.println("[eth] link/IP lost");
        s_eth_ip = false;
        break;
    default:
        break;
    }
}

/* ------------------------------------------------------------------------- OTA rollback */

static void ota_rollback(const char *why)
{
    Serial.printf("[ota] %s -> rolling back\n", why);
    Preferences p;
    if (p.begin("gwota", false)) { p.putUChar("pending", 0); p.putUChar("boots", 0); p.end(); }
    if (!Update.rollBack()) {                               /* previous image becomes boot image */
        const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
        if (other) esp_ota_set_boot_partition(other);
    }
    delay(200);
    ESP.restart();
}

static void ota_boot_check(void)
{
    Preferences p;
    if (!p.begin("gwota", false)) return;
    s_ota_pending = p.getUChar("pending", 0) == 1;
    if (s_ota_pending) {
        uint8_t boots = p.getUChar("boots", 0) + 1;
        p.putUChar("boots", boots);
        p.end();
        Serial.printf("[ota] new image, unconfirmed boot %u/%u\n", boots, GW_OTA_MAX_BOOTS);
        if (boots > GW_OTA_MAX_BOOTS) ota_rollback("too many unconfirmed boots");
        return;
    }
    p.end();
}

static void ota_confirm(void)
{
    if (s_ota_pending) {
        Preferences p;
        if (p.begin("gwota", false)) { p.putUChar("pending", 0); p.putUChar("boots", 0); p.end(); }
        s_ota_pending = false;
        Serial.println("[ota] new firmware confirmed (MQTT connected)");
    }
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(running, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_ota_mark_app_valid_cancel_rollback();
    }
}

/* ------------------------------------------------------------------------- MQTT */

static void publish_event(const char *event, const char *detail)
{
    char buf[256];
    int n = snprintf(buf, sizeof(buf), "{\"v\":1,\"gw\":\"%s\",\"online\":true,\"event\":\"%s\","
                     "\"detail\":\"%s\",\"ts\":%lld}", s_cfg.gw_id, event, detail, (long long)now_ms());
    if (n > 0 && n < (int)sizeof(buf)) mqtt_publish(s_cfg.topic_status, buf, n, false);
}

static void on_mqtt_message(char *topic, uint8_t *payload, unsigned int len)
{
    (void)topic;
    char cmd[24];
    const char *data = (const char *)payload;
    if (!gw_json_get_str(data, (int)len, "cmd", cmd, sizeof(cmd))) {
        Serial.println("[mqtt] command without \"cmd\"");
        return;
    }
    if (strcmp(cmd, "ota") == 0) {
        if (!gw_json_get_str(data, (int)len, "url", s_cmd_url, sizeof(s_cmd_url)) ||
            strncmp(s_cmd_url, "https://", 8) != 0) {
            Serial.println("[mqtt] ota: missing/insecure url");
            return;
        }
        s_cmd = CMD_OTA;
    } else if (strcmp(cmd, "reboot") == 0) {
        s_cmd = CMD_REBOOT;
    } else if (strcmp(cmd, "heartbeat") == 0) {
        s_cmd = CMD_HEARTBEAT;
    } else {
        Serial.printf("[mqtt] unknown command '%s'\n", cmd);
    }
}

static void mqtt_setup(void)
{
    if (s_cfg.mqtt_tls) {
        if (s_cfg.ca_pem)   s_tls.setCACert(s_cfg.ca_pem);
        if (s_cfg.cert_pem) s_tls.setCertificate(s_cfg.cert_pem);
        if (s_cfg.key_pem)  s_tls.setPrivateKey(s_cfg.key_pem);
        s_tls.setHandshakeTimeout(10);
        s_mqtt.setClient(s_tls);
    } else {
        s_mqtt.setClient(s_plain);                          /* bench tests only */
    }
    s_mqtt.setServer(s_cfg.mqtt_host, s_cfg.mqtt_port);
    s_mqtt.setCallback(on_mqtt_message);
    s_mqtt.setKeepAlive(30);
    s_mqtt.setSocketTimeout(10);
    s_mqtt.setBufferSize(GW_JSON_BUF_LEN + 256);           /* topic + header + 50-tag batch */
}

static void mqtt_service(void)
{
    if (s_mqtt.connected()) {
        s_mqtt.loop();
        return;
    }
    if (s_was_connected) {
        s_was_connected = false;
        s_mqtt_reconnects++;
        Serial.println("[mqtt] disconnected");
    }
    if (!s_eth_ip || millis() - s_last_mqtt_try_ms < 5000) return;   /* reconnect every 5 s */
    s_last_mqtt_try_ms = millis();

    static const char lwt[] = "{\"v\":1,\"online\":false}";
    Serial.printf("[mqtt] connecting to %s:%u ...\n", s_cfg.mqtt_host, s_cfg.mqtt_port);
    if (s_mqtt.connect(s_cfg.gw_id, NULL, NULL, s_cfg.topic_status, 1, true, lwt)) {
        Serial.println("[mqtt] connected");
        s_was_connected = true;
        s_mqtt.subscribe(s_cfg.topic_cmd, 1);
        s_mqtt.subscribe(s_cfg.topic_cmd_all, 1);
        ota_confirm();
        s_cmd = CMD_HEARTBEAT;                              /* announce online immediately */
    } else {
        char err[96] = "";
        if (s_cfg.mqtt_tls) s_tls.lastError(err, sizeof(err));
        Serial.printf("[mqtt] connect failed state=%d %s\n", s_mqtt.state(), err);
    }
}

/* ------------------------------------------------------------------------- batches */

static void publish_batch(void)
{
    agg_table_t *t = ble_scan_swap();
    s_tags_last_win = (uint32_t)t->used;
    s_dropped_total += t->dropped;
    if (t->used > 0 && s_mqtt.connected()) {
        size_t cursor = 0;
        uint32_t part = 0;
        int64_t ts = now_ms();
        for (;;) {
            int n = agg_build_json(t, &cursor, GW_TAGS_PER_MESSAGE, s_json, GW_JSON_BUF_LEN, s_cfg.gw_id,
                                   ts, s_seq, part, GW_BATCH_PERIOD_S, time_ok());
            if (n <= 0) break;
            /* QoS 0: a lost batch is covered by the 5-min location window */
            mqtt_publish(s_cfg.topic_tags, s_json, (size_t)n, false);
            part++;
        }
    }
    s_seq++;
    ble_scan_release(t);
}

/* ------------------------------------------------------------------------- heartbeat */

static void publish_heartbeat(void)
{
    ble_scan_stats_t st;
    ble_scan_get_stats(&st);
    char temp[16] = "null";
#if SOC_TEMP_SENSOR_SUPPORTED
    snprintf(temp, sizeof(temp), "%.1f", temperatureRead());
#endif
    char buf[512];
    int n = snprintf(buf, sizeof(buf),
        "{\"v\":1,\"gw\":\"%s\",\"online\":true,\"ts\":%lld,\"ts_ok\":%s,"
        "\"uptime_s\":%lld,\"fw\":\"%s\",\"ip\":\"%s\",\"adv_reports\":%lu,"
        "\"tag_reports\":%lu,\"tags_last_win\":%lu,\"dropped\":%lu,"
        "\"scan_restarts\":%lu,\"mqtt_reconnects\":%lu,\"heap\":%lu,"
        "\"min_heap\":%lu,\"temp_c\":%s}",
        s_cfg.gw_id, (long long)now_ms(), time_ok() ? "true" : "false",
        (long long)(esp_timer_get_time() / 1000000), GW_FW_VERSION, ETH.localIP().toString().c_str(),
        (unsigned long)st.adv_reports, (unsigned long)st.tag_reports, (unsigned long)s_tags_last_win,
        (unsigned long)s_dropped_total, (unsigned long)st.scan_restarts, (unsigned long)s_mqtt_reconnects,
        (unsigned long)ESP.getFreeHeap(), (unsigned long)ESP.getMinFreeHeap(), temp);
    if (n > 0 && n < (int)sizeof(buf)) mqtt_publish(s_cfg.topic_status, buf, (size_t)n, true);
}

/* ------------------------------------------------------------------------- OTA */

static void do_ota(const char *url)
{
    Serial.printf("[ota] from %s\n", url);
    publish_event("ota_start", "");
    s_mqtt.loop();
    s_mqtt.disconnect();                                    /* frees the MQTT TLS session (heap) */
    s_tls.stop();

    NetworkClientSecure ota;
    if (s_cfg.ca_pem)   ota.setCACert(s_cfg.ca_pem);
    if (s_cfg.cert_pem) ota.setCertificate(s_cfg.cert_pem);
    if (s_cfg.key_pem)  ota.setPrivateKey(s_cfg.key_pem);
    httpUpdate.rebootOnUpdate(false);
    httpUpdate.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);

    t_httpUpdate_return r = httpUpdate.update(ota, url);
    if (r == HTTP_UPDATE_OK) {
        s_last_mqtt_try_ms = 0;
        mqtt_service();                                     /* reconnect to report the result */
        publish_event("ota_ok", "rebooting");
        s_mqtt.loop();
        /* set AFTER the reconnect above (its ota_confirm() would clear the flag) */
        Preferences p;
        if (p.begin("gwota", false)) { p.putUChar("pending", 1); p.putUChar("boots", 0); p.end(); }
        delay(1000);
        ESP.restart();
    }
    String err = httpUpdate.getLastErrorString();
    Serial.printf("[ota] failed: %s\n", err.c_str());
    s_last_mqtt_try_ms = 0;
    mqtt_service();
    publish_event("ota_failed", err.c_str());
}

/* ------------------------------------------------------------------------- health monitor */

static void monitor_tick(void)
{
    ble_scan_stats_t st;
    ble_scan_get_stats(&st);
    if (st.adv_reports == s_mon_last_reports) {
        /* no advertising heard at all for a minute: scan probably stalled */
        s_silent_min++;
        Serial.printf("[mon] no BLE reports for %d min, restarting scan\n", s_silent_min);
        ble_scan_restart();
        if (s_silent_min >= GW_SCAN_STALL_REBOOT_MIN) ESP.restart();
    } else {
        s_silent_min = 0;
    }
    s_mon_last_reports = st.adv_reports;

    /* new image that never reached the broker -> roll back */
    if (s_ota_pending && esp_timer_get_time() / 1000000 > GW_OTA_CONFIRM_S) {
        ota_rollback("new firmware not confirmed in time");
    }
}

/* ------------------------------------------------------------------------- entry */

void setup()
{
    Serial.begin(115200);
    Serial.printf("\nRTLS gateway %s\n", GW_FW_VERSION);
    ota_boot_check();
    gw_config_load(&s_cfg);

    s_json = (char *)malloc(GW_JSON_BUF_LEN);
    if (!s_json) ESP.restart();

    if (!ble_scan_start(GW_TAG_COMPANY_ID, GW_TAG_TABLE_SIZE)) {
        Serial.println("[ble] init failed");
        delay(1000);
        ESP.restart();
    }

    Network.onEvent(on_net_event);
    if (!ETH.begin(ETH_PHY_LAN8720, GW_ETH_PHY_ADDR, GW_ETH_MDC_GPIO, GW_ETH_MDIO_GPIO,
                   GW_ETH_POWER_GPIO, GW_ETH_CLK_MODE)) {
        Serial.println("[eth] begin failed");
    }

    Serial.println("[eth] waiting for IP...");
    while (!s_eth_ip) delay(100);                           /* BLE scanning already runs */

    configTime(0, 0, s_cfg.ntp_server);
    for (int i = 0; i < 100 && !time_ok(); i++) delay(100); /* continue anyway; server corrects */
    Serial.printf("[ntp] %s\n", time_ok() ? "synchronised" : "not synchronised (continuing)");

    mqtt_setup();
    s_last_batch_ms = s_last_hb_ms = s_last_mon_ms = millis();
}

void loop()
{
    mqtt_service();

    uint32_t now = millis();
    if (now - s_last_batch_ms >= GW_BATCH_PERIOD_S * 1000UL) {
        s_last_batch_ms += GW_BATCH_PERIOD_S * 1000UL;
        if (now - s_last_batch_ms > GW_BATCH_PERIOD_S * 1000UL) s_last_batch_ms = now;  /* after OTA etc. */
        publish_batch();
    }

    int cmd = s_cmd;
    s_cmd = CMD_NONE;
    if (cmd == CMD_OTA) {
        do_ota(s_cmd_url);
    } else if (cmd == CMD_REBOOT) {
        publish_event("reboot", "command");
        s_mqtt.loop();
        delay(500);
        ESP.restart();
    }
    if (cmd == CMD_HEARTBEAT || now - s_last_hb_ms >= GW_HEARTBEAT_S * 1000UL) {
        s_last_hb_ms = now;
        publish_heartbeat();
    }

    if (now - s_last_mon_ms >= 60000UL) {
        s_last_mon_ms = now;
        monitor_tick();
    }
    delay(5);
}
