#include "status_led.h"
#include "driver/gpio.h"
#include "driver/rmt_tx.h"
#include "driver/rmt_encoder.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"

#ifdef TRACKER_TCALL
#define LED_GPIO GPIO_NUM_12
#else
#define LED_GPIO GPIO_NUM_32
#endif
static portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
static status_led_state_t state;
#ifndef TRACKER_TCALL
static rmt_channel_handle_t channel;
static rmt_encoder_handle_t encoder;
#endif
static SemaphoreHandle_t stopped;
#ifndef TRACKER_TCALL
static rmt_symbol_word_t symbols[25];
#endif
static bool running;

void status_led_set(status_led_flag_t flag, bool enabled)
{
    portENTER_CRITICAL(&mux);
    if(enabled)state.flags|=flag;else state.flags&=~flag;
    portEXIT_CRITICAL(&mux);
}
void status_led_power(bool external, bool battery, int percent)
{
    portENTER_CRITICAL(&mux);
    state.external_power=external;state.battery_power=battery;state.battery_percent=percent;
    portEXIT_CRITICAL(&mux);
}
void status_led_fix(void)
{
    uint64_t now=esp_timer_get_time()/1000;
    portENTER_CRITICAL(&mux);
    state.flags|=STATUS_LED_FIX;state.fix_ms=now;
    portEXIT_CRITICAL(&mux);
}
void status_led_acknowledged(void)
{
    uint64_t now=esp_timer_get_time()/1000;
    portENTER_CRITICAL(&mux);
    state.ack_until_ms=now+STATUS_LED_ACK_MS;
    portEXIT_CRITICAL(&mux);
}
static esp_err_t transmit(status_led_rgb_t color)
{
#ifdef TRACKER_TCALL
    return gpio_set_level(LED_GPIO,color.green || color.red || color.blue);
#else
    uint32_t grb=((uint32_t)color.green<<16)|((uint32_t)color.red<<8)|color.blue;
    for(unsigned i=0;i<24;i++) {
        bool one=(grb&(1U<<(23-i)))!=0;
        symbols[i]=(rmt_symbol_word_t){.level0=1,.duration0=one?8:3,.level1=0,.duration1=one?4:9};
    }
    symbols[24]=(rmt_symbol_word_t){.level0=0,.duration0=2000,.level1=0,.duration1=2000};
    rmt_transmit_config_t options={0};
    esp_err_t err=rmt_transmit(channel,encoder,symbols,sizeof(symbols),&options);
    return err==ESP_OK?rmt_tx_wait_all_done(channel,100):err;
#endif
}
static void led_task(void *arg)
{
    (void)arg;
    status_led_rgb_t previous={255,255,255};
    bool usable=true;
    for(;;) {
        status_led_state_t snapshot;
        portENTER_CRITICAL(&mux);snapshot=state;portEXIT_CRITICAL(&mux);
        status_led_rgb_t color=status_led_color(&snapshot,esp_timer_get_time()/1000);
        if(usable && (snapshot.sleeping || color.red!=previous.red || color.green!=previous.green || color.blue!=previous.blue)) {
            esp_err_t err=transmit(color);
            if(err!=ESP_OK) {
                ESP_LOGE("status_led","RMT output stopped: %s",esp_err_to_name(err));
#ifndef TRACKER_TCALL
                rmt_disable(channel);
#endif
                usable=false;
            }
            previous=color;
        }
        if(snapshot.sleeping) {
#ifndef TRACKER_TCALL
            if(usable)rmt_disable(channel);
#endif
            gpio_reset_pin(LED_GPIO);gpio_set_level(LED_GPIO,0);gpio_set_direction(LED_GPIO,GPIO_MODE_OUTPUT);
            gpio_hold_en(LED_GPIO);gpio_deep_sleep_hold_en();
            xSemaphoreGive(stopped);vTaskDelete(NULL);
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
esp_err_t status_led_init(bool cold_start)
{
    gpio_hold_dis(LED_GPIO);
    state=(status_led_state_t){.cold_start=cold_start,.battery_percent=-1,.started_ms=esp_timer_get_time()/1000};
    stopped=xSemaphoreCreateBinary();
    if(!stopped)return ESP_ERR_NO_MEM;
#ifdef TRACKER_TCALL
    esp_err_t err=gpio_set_direction(LED_GPIO,GPIO_MODE_OUTPUT);
    if(err!=ESP_OK)goto fail;
#else
    rmt_tx_channel_config_t options={.gpio_num=LED_GPIO,.clk_src=RMT_CLK_SRC_DEFAULT,
        .resolution_hz=10000000,.mem_block_symbols=64,.trans_queue_depth=1};
    esp_err_t err=rmt_new_tx_channel(&options,&channel);
    if(err!=ESP_OK)goto fail;
    rmt_copy_encoder_config_t copy={};
    err=rmt_new_copy_encoder(&copy,&encoder);
    if(err!=ESP_OK)goto fail;
    err=rmt_enable(channel);
    if(err!=ESP_OK)goto fail;
#endif
    if(xTaskCreate(led_task,"status_led",3072,NULL,2,NULL)==pdPASS) {
        running=true;return ESP_OK;
    }
#ifndef TRACKER_TCALL
    rmt_disable(channel);
#endif
    err=ESP_ERR_NO_MEM;
fail:
#ifndef TRACKER_TCALL
    if(encoder){rmt_del_encoder(encoder);encoder=NULL;}
    if(channel){rmt_del_channel(channel);channel=NULL;}
#endif
    vSemaphoreDelete(stopped);stopped=NULL;
    return err;
}
void status_led_sleep(void)
{
    if(!running)return;
    portENTER_CRITICAL(&mux);state.sleeping=true;portEXIT_CRITICAL(&mux);
    xSemaphoreTake(stopped,portMAX_DELAY);
    running=false;
}
