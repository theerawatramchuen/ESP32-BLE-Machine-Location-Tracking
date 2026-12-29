/* Battery voltage through the divider on TAG_VBAT_GPIO (ADC1, 11 dB, eFuse-calibrated mV).
 * If TAG_VBAT_EN_GPIO >= 0 the divider switch is enabled only during the measurement and the
 * "off" level is latched through deep sleep with GPIO hold (fit an external pull too).     */
#include <Arduino.h>
#include "driver/gpio.h"
#include "soc/soc_caps.h"
#include "tag_config.h"

#define VBAT_SAMPLES 8

bool battery_read_mv(uint16_t *out_mv)
{
    *out_mv = 0;

#if TAG_VBAT_EN_GPIO >= 0
    gpio_hold_dis((gpio_num_t)TAG_VBAT_EN_GPIO);
    pinMode(TAG_VBAT_EN_GPIO, OUTPUT);
    digitalWrite(TAG_VBAT_EN_GPIO, TAG_VBAT_EN_ACTIVE_HIGH ? HIGH : LOW);
    delayMicroseconds(TAG_VBAT_SETTLE_US);
#endif

    analogSetPinAttenuation(TAG_VBAT_GPIO, ADC_11db);
    uint32_t sum = 0;
    int n = 0;
    for (int i = 0; i < VBAT_SAMPLES; i++) {
        uint32_t mv = analogReadMilliVolts(TAG_VBAT_GPIO);   /* calibrated (curve fitting on C3) */
        if (mv > 0) {
            sum += mv;
            n++;
        }
    }

#if TAG_VBAT_EN_GPIO >= 0
    digitalWrite(TAG_VBAT_EN_GPIO, TAG_VBAT_EN_ACTIVE_HIGH ? LOW : HIGH);
    gpio_hold_en((gpio_num_t)TAG_VBAT_EN_GPIO);
#if !SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP
    gpio_deep_sleep_hold_en();
#endif
#endif

    if (n == 0) return false;
    uint32_t vbat = (sum / n) * (uint32_t)TAG_VBAT_DIV_RATIO_X1000 / 1000;
    *out_mv = vbat > 65535 ? 65535 : (uint16_t)vbat;
    return true;
}
