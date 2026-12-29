#include "battery.h"
#include "tag_config.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "esp_rom_sys.h"
#include "soc/soc_caps.h"

#define VBAT_SAMPLES 8

esp_err_t battery_read_mv(uint16_t *out_mv)
{
    esp_err_t err;
    adc_unit_t unit;
    adc_channel_t chan;
    adc_oneshot_unit_handle_t adc = NULL;
    adc_cali_handle_t cali = NULL;
    int sum_mv = 0, n = 0;

    *out_mv = 0;
    err = adc_oneshot_io_to_channel(CONFIG_TAG_VBAT_GPIO, &unit, &chan);
    if (err != ESP_OK) return err;

#if CONFIG_TAG_VBAT_EN_GPIO >= 0
    gpio_hold_dis(CONFIG_TAG_VBAT_EN_GPIO);
    gpio_config_t en = {
        .pin_bit_mask = 1ULL << CONFIG_TAG_VBAT_EN_GPIO, .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&en);
    gpio_set_level(CONFIG_TAG_VBAT_EN_GPIO, CONFIG_TAG_VBAT_EN_ACTIVE_HIGH ? 1 : 0);
    esp_rom_delay_us(CONFIG_TAG_VBAT_SETTLE_US);
#endif

    adc_oneshot_unit_init_cfg_t ucfg = { .unit_id = unit, .ulp_mode = ADC_ULP_MODE_DISABLE };
    err = adc_oneshot_new_unit(&ucfg, &adc);
    if (err != ESP_OK) goto out;
    adc_oneshot_chan_cfg_t ccfg = { .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT };
    err = adc_oneshot_config_channel(adc, chan, &ccfg);
    if (err != ESP_OK) goto out;

#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
    adc_cali_curve_fitting_config_t cal = {
        .unit_id = unit, .chan = chan, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    err = adc_cali_create_scheme_curve_fitting(&cal, &cali);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t cal = {
        .unit_id = unit, .atten = ADC_ATTEN_DB_12, .bitwidth = ADC_BITWIDTH_DEFAULT,
    };
    err = adc_cali_create_scheme_line_fitting(&cal, &cali);
#else
    err = ESP_ERR_NOT_SUPPORTED;
#endif
    if (err != ESP_OK) goto out;

    for (int i = 0; i < VBAT_SAMPLES; i++) {
        int raw, mv;
        if (adc_oneshot_read(adc, chan, &raw) == ESP_OK &&
            adc_cali_raw_to_voltage(cali, raw, &mv) == ESP_OK) {
            sum_mv += mv;
            n++;
        }
    }
    if (n == 0) {
        err = ESP_FAIL;
        goto out;
    }
    /* divider ratio = (Rtop + Rbottom) / Rbottom, given x1000 */
    uint32_t vbat = (uint32_t)(sum_mv / n) * CONFIG_TAG_VBAT_DIV_RATIO_X1000 / 1000;
    *out_mv = vbat > 65535 ? 65535 : (uint16_t)vbat;
    err = ESP_OK;

out:
    if (cali) {
#if ADC_CALI_SCHEME_CURVE_FITTING_SUPPORTED
        adc_cali_delete_scheme_curve_fitting(cali);
#elif ADC_CALI_SCHEME_LINE_FITTING_SUPPORTED
        adc_cali_delete_scheme_line_fitting(cali);
#endif
    }
    if (adc) adc_oneshot_del_unit(adc);
#if CONFIG_TAG_VBAT_EN_GPIO >= 0
    /* Switch off and latch the level through deep sleep (fit an external pull resistor too). */
    gpio_set_level(CONFIG_TAG_VBAT_EN_GPIO, CONFIG_TAG_VBAT_EN_ACTIVE_HIGH ? 0 : 1);
    gpio_hold_en(CONFIG_TAG_VBAT_EN_GPIO);
#if !SOC_GPIO_SUPPORT_HOLD_SINGLE_IO_IN_DSLP
    gpio_deep_sleep_hold_en();
#endif
#endif
    return err;
}
