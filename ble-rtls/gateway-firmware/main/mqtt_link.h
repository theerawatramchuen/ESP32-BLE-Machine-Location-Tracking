#pragma once
#include <stdbool.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_err.h"
#include "gw_config.h"

typedef enum { GW_CMD_NONE = 0, GW_CMD_OTA, GW_CMD_REBOOT, GW_CMD_HEARTBEAT } gw_cmd_type_t;

typedef struct {
    gw_cmd_type_t type;
    char url[256];
} gw_cmd_t;

esp_err_t mqtt_link_start(const gw_config_t *cfg, QueueHandle_t cmd_queue);
bool mqtt_link_connected(void);
int  mqtt_link_publish(const char *topic, const char *data, int len, int qos, bool retain);
uint32_t mqtt_link_reconnects(void);
