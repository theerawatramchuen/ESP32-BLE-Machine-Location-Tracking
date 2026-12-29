/* MQTT over TLS with per-gateway X.509 client certificate (handoff §5, §8.1) */
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "mqtt_client.h"
#include "mqtt_link.h"
#include "json_min.h"

static const char *TAG = "mqtt";
static esp_mqtt_client_handle_t s_client;
static const gw_config_t *s_cfg;
static QueueHandle_t s_cmdq;
static volatile bool s_connected;
static volatile uint32_t s_reconnects;

static void handle_cmd(const char *data, int len)
{
    char cmd[24];
    gw_cmd_t c = { 0 };
    if (!gw_json_get_str(data, len, "cmd", cmd, sizeof(cmd))) {
        ESP_LOGW(TAG, "command without \"cmd\"");
        return;
    }
    if (strcmp(cmd, "ota") == 0) {
        if (!gw_json_get_str(data, len, "url", c.url, sizeof(c.url)) ||
            strncmp(c.url, "https://", 8) != 0) {
            ESP_LOGW(TAG, "ota: missing/insecure url");
            return;
        }
        c.type = GW_CMD_OTA;
    } else if (strcmp(cmd, "reboot") == 0) {
        c.type = GW_CMD_REBOOT;
    } else if (strcmp(cmd, "heartbeat") == 0) {
        c.type = GW_CMD_HEARTBEAT;
    } else {
        ESP_LOGW(TAG, "unknown command '%s'", cmd);
        return;
    }
    xQueueSend(s_cmdq, &c, 0);
}

static void mark_app_valid(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(running, &st) == ESP_OK && st == ESP_OTA_IMG_PENDING_VERIFY) {
        ESP_LOGI(TAG, "new firmware confirmed (MQTT connected)");
        esp_ota_mark_app_valid_cancel_rollback();
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_mqtt_event_handle_t ev = data;
    switch ((esp_mqtt_event_id_t)id) {
    case MQTT_EVENT_CONNECTED:
        s_connected = true;
        ESP_LOGI(TAG, "connected");
        esp_mqtt_client_subscribe(s_client, s_cfg->topic_cmd, 1);
        esp_mqtt_client_subscribe(s_client, s_cfg->topic_cmd_all, 1);
        mark_app_valid();
        {
            gw_cmd_t hb = { .type = GW_CMD_HEARTBEAT };   /* announce online immediately */
            xQueueSend(s_cmdq, &hb, 0);
        }
        break;
    case MQTT_EVENT_DISCONNECTED:
        if (s_connected) s_reconnects++;
        s_connected = false;
        ESP_LOGW(TAG, "disconnected");
        break;
    case MQTT_EVENT_DATA:
        /* commands are small; ignore fragmented messages */
        if (ev->total_data_len == ev->data_len && ev->current_data_offset == 0) {
            handle_cmd(ev->data, ev->data_len);
        }
        break;
    case MQTT_EVENT_ERROR:
        if (ev->error_handle && ev->error_handle->error_type == MQTT_ERROR_TYPE_TCP_TRANSPORT) {
            ESP_LOGW(TAG, "transport error: tls=0x%x sock_errno=%d",
                     ev->error_handle->esp_tls_last_esp_err,
                     ev->error_handle->esp_transport_sock_errno);
        }
        break;
    default:
        break;
    }
}

esp_err_t mqtt_link_start(const gw_config_t *cfg, QueueHandle_t cmd_queue)
{
    static const char lwt[] = "{\"v\":1,\"online\":false}";
    s_cfg = cfg;
    s_cmdq = cmd_queue;

    esp_mqtt_client_config_t mc = {
        .broker.address.uri = cfg->mqtt_uri,
        .broker.verification.certificate = cfg->ca_pem,
        .credentials.client_id = cfg->gw_id,
        .credentials.authentication.certificate = cfg->cert_pem,
        .credentials.authentication.key = cfg->key_pem,
        .session.keepalive = 30,
        .session.last_will.topic = cfg->topic_status,
        .session.last_will.msg = lwt,
        .session.last_will.msg_len = sizeof(lwt) - 1,
        .session.last_will.qos = 1,
        .session.last_will.retain = 1,
        .network.reconnect_timeout_ms = 5000,
        .network.timeout_ms = 10000,
        .buffer.size = 2048,
        .buffer.out_size = 8192,
        .task.stack_size = 6144,
    };
    s_client = esp_mqtt_client_init(&mc);
    if (!s_client) return ESP_FAIL;
    esp_mqtt_client_register_event(s_client, ESP_EVENT_ANY_ID, on_event, NULL);
    return esp_mqtt_client_start(s_client);
}

bool mqtt_link_connected(void)
{
    return s_connected;
}

int mqtt_link_publish(const char *topic, const char *data, int len, int qos, bool retain)
{
    if (!s_connected) return -1;
    return esp_mqtt_client_publish(s_client, topic, data, len, qos, retain ? 1 : 0);
}

uint32_t mqtt_link_reconnects(void)
{
    return s_reconnects;
}
