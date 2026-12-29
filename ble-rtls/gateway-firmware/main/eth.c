/* Ethernet (RMII + LAN8720) bring-up for Olimex ESP32-POE-ISO / WT32-ETH01 / custom boards */
#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "esp_eth.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "sdkconfig.h"
#include "eth.h"

static const char *TAG = "eth";
static EventGroupHandle_t s_ev;
static esp_netif_t *s_netif;
#define BIT_GOT_IP BIT0

static void on_eth_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    switch (id) {
    case ETHERNET_EVENT_CONNECTED:    ESP_LOGI(TAG, "link up"); break;
    case ETHERNET_EVENT_DISCONNECTED: ESP_LOGW(TAG, "link down");
                                      xEventGroupClearBits(s_ev, BIT_GOT_IP); break;
    default: break;
    }
}

static void on_ip_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id == IP_EVENT_ETH_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)data;
        ESP_LOGI(TAG, "IP " IPSTR, IP2STR(&e->ip_info.ip));
        xEventGroupSetBits(s_ev, BIT_GOT_IP);
    } else if (id == IP_EVENT_ETH_LOST_IP) {
        xEventGroupClearBits(s_ev, BIT_GOT_IP);
    }
}

esp_err_t eth_start(const char *hostname)
{
    s_ev = xEventGroupCreate();

#if CONFIG_GW_ETH_PHY_POWER_GPIO >= 0
    gpio_reset_pin(CONFIG_GW_ETH_PHY_POWER_GPIO);
    gpio_set_direction(CONFIG_GW_ETH_PHY_POWER_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(CONFIG_GW_ETH_PHY_POWER_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(20));
#endif

    eth_mac_config_t mac_cfg = ETH_MAC_DEFAULT_CONFIG();
    eth_esp32_emac_config_t emac_cfg = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    /* SMI pins keep the defaults MDC=GPIO23 / MDIO=GPIO18 used by both supported boards */
#if CONFIG_GW_ETH_CLK_OUT_GPIO17
    emac_cfg.clock_config.rmii.clock_mode = EMAC_CLK_OUT;
    emac_cfg.clock_config.rmii.clock_gpio = (emac_rmii_clock_gpio_t)17;   /* EMAC_CLK_OUT_180 */
#else
    emac_cfg.clock_config.rmii.clock_mode = EMAC_CLK_EXT_IN;
    emac_cfg.clock_config.rmii.clock_gpio = (emac_rmii_clock_gpio_t)0;    /* EMAC_CLK_IN */
#endif
    esp_eth_mac_t *mac = esp_eth_mac_new_esp32(&emac_cfg, &mac_cfg);

    eth_phy_config_t phy_cfg = ETH_PHY_DEFAULT_CONFIG();
    phy_cfg.phy_addr = CONFIG_GW_ETH_PHY_ADDR;
    phy_cfg.reset_gpio_num = -1;
    esp_eth_phy_t *phy = esp_eth_phy_new_lan87xx(&phy_cfg);

    esp_eth_config_t cfg = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t eth = NULL;
    esp_err_t err = esp_eth_driver_install(&cfg, &eth);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "driver install failed: %s", esp_err_to_name(err));
        return err;
    }

    esp_netif_config_t ncfg = ESP_NETIF_DEFAULT_ETH();
    s_netif = esp_netif_new(&ncfg);
    esp_netif_set_hostname(s_netif, hostname);
    ESP_ERROR_CHECK(esp_netif_attach(s_netif, esp_eth_new_netif_glue(eth)));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_eth_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_ip_event, NULL));
    return esp_eth_start(eth);
}

bool eth_wait_ip(int timeout_ms)
{
    EventBits_t b = xEventGroupWaitBits(s_ev, BIT_GOT_IP, pdFALSE, pdTRUE,
                                        timeout_ms < 0 ? portMAX_DELAY : pdMS_TO_TICKS(timeout_ms));
    return (b & BIT_GOT_IP) != 0;
}

bool eth_has_ip(void)
{
    return s_ev && (xEventGroupGetBits(s_ev) & BIT_GOT_IP);
}

void eth_get_ip_str(char *buf, int len)
{
    esp_netif_ip_info_t ip;
    if (s_netif && esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
        snprintf(buf, len, IPSTR, IP2STR(&ip.ip));
    } else {
        snprintf(buf, len, "0.0.0.0");
    }
}
