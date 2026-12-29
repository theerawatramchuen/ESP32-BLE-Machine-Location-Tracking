#pragma once
#include <stdint.h>
#include "esp_err.h"

/* Measures battery voltage (mV, at the cell) through the divider on CONFIG_TAG_VBAT_GPIO.
 * If CONFIG_TAG_VBAT_EN_GPIO >= 0 the divider switch is enabled only during the measurement. */
esp_err_t battery_read_mv(uint16_t *out_mv);
