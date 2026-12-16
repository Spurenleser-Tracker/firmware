#include "battery.h"
#include "esp_adc/adc_oneshot.h"
#include "esp_adc/adc_cali.h"
#include "esp_adc/adc_cali_scheme.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

power_reading_t battery_read(void)
{
#ifdef TRACKER_TCALL
    return (power_reading_t){.source=POWER_SOURCE_EXTERNAL,.percent=-1};
#else
    adc_oneshot_unit_handle_t unit;
    adc_oneshot_unit_init_cfg_t options={.unit_id=ADC_UNIT_1};
    if(adc_oneshot_new_unit(&options,&unit)!=ESP_OK)return power_reading(false,0);
    adc_oneshot_chan_cfg_t channel={.atten=ADC_ATTEN_DB_12,.bitwidth=ADC_BITWIDTH_DEFAULT};
    adc_cali_line_fitting_config_t calibration={.unit_id=ADC_UNIT_1,.atten=ADC_ATTEN_DB_12,
        .bitwidth=ADC_BITWIDTH_DEFAULT,.default_vref=1100};
    adc_cali_handle_t cali=NULL;
    bool ok=adc_oneshot_config_channel(unit,ADC_CHANNEL_7,&channel)==ESP_OK &&
        adc_cali_create_scheme_line_fitting(&calibration,&cali)==ESP_OK;
    int sum=0;
    for(unsigned i=0;ok && i<32;i++) {
        int raw,mv;
        ok=adc_oneshot_read(unit,ADC_CHANNEL_7,&raw)==ESP_OK && adc_cali_raw_to_voltage(cali,raw,&mv)==ESP_OK;
        if(ok)sum+=mv;
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    if(cali)adc_cali_delete_scheme_line_fitting(cali);
    adc_oneshot_del_unit(unit);
    if(!ok)return power_reading(false,0);
    // R63/R62 are 100k/100k: battery voltage is twice ADC voltage.
    return power_reading(true,(sum+8)/16);
#endif
}
