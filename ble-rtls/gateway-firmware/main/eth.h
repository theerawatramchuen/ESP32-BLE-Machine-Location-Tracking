#pragma once
#include <stdbool.h>
#include "esp_err.h"

esp_err_t eth_start(const char *hostname);
bool eth_wait_ip(int timeout_ms);
bool eth_has_ip(void);
void eth_get_ip_str(char *buf, int len);
