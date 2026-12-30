#include "cellular.h"
#include "device_tls.h"
#include <stdatomic.h>
#ifdef TRACKER_CMUX
#include "cmux.h"
static uint32_t live_revision;
static unsigned reuse_count;
#endif
#include "driver/uart.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_netif.h"
#include "esp_netif_ppp.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

static esp_netif_t *netif;
static EventGroupHandle_t events;
static atomic_bool receiving;
#define CONNECTED 1
#define CLOSED 2
#define RX_STOPPED 4
static esp_err_t transmit(void *handle,void *data,size_t len)
{
    (void)handle;
#ifdef TRACKER_CMUX
    if(cmux_active())return cmux_write(MUX_DATA,data,len)==(int)len?ESP_OK:ESP_FAIL;
#endif
    return uart_write_bytes(UART_NUM_1,data,len)==(int)len?ESP_OK:ESP_FAIL;
}
static void event(void *arg,esp_event_base_t base,int32_t id,void *data)
{
    (void)arg;(void)data;
    if(base==IP_EVENT && id==IP_EVENT_PPP_GOT_IP) {
        esp_netif_dns_info_t dns={.ip.type=ESP_IPADDR_TYPE_V4};
        dns.ip.u_addr.ip4.addr=inet_addr("8.8.8.8");esp_netif_set_dns_info(netif,ESP_NETIF_DNS_MAIN,&dns);
        dns.ip.u_addr.ip4.addr=inet_addr("1.1.1.1");esp_netif_set_dns_info(netif,ESP_NETIF_DNS_BACKUP,&dns);
        esp_netif_set_default_netif(netif);
        ESP_LOGI("cellular","Mobile data connected");xEventGroupSetBits(events,CONNECTED);}
    if(base==IP_EVENT && id==IP_EVENT_PPP_LOST_IP)xEventGroupClearBits(events,CONNECTED);
    if(base==NETIF_PPP_STATUS && id>0 && id<NETIF_PPP_PHASE_DEAD) {
        ESP_LOGI("cellular","PPP status=%ld",(long)id);xEventGroupSetBits(events,CLOSED);
    }
}
static void reader(void *arg)
{
    (void)arg;uint8_t bytes[1024];
    while(atomic_load(&receiving)) {
        int size=
#ifdef TRACKER_CMUX
            cmux_active()?cmux_read(MUX_DATA,bytes,sizeof(bytes),50):
#endif
            uart_read_bytes(UART_NUM_1,bytes,sizeof(bytes),pdMS_TO_TICKS(50));
        if(size>0)esp_netif_receive(netif,bytes,size,NULL);
    }
    xEventGroupSetBits(events,RX_STOPPED);vTaskDelete(NULL);
}
#ifdef TRACKER_CMUX
unsigned cellular_session_uses(void)
{
    return cmux_active() && atomic_load(&receiving)?reuse_count+1:0;
}
bool cellular_keep_live(const tracker_config_t *config)
{
    return cmux_active() && atomic_load(&receiving) && config->revision==live_revision &&
        power_live_tracking(POWER_SOURCE_EXTERNAL) && (xEventGroupGetBits(events)&(CONNECTED|CLOSED))==CONNECTED;
}
void cellular_check_live(const tracker_config_t *config)
{
    if(cmux_active() && !cellular_keep_live(config))cellular_disconnect();
}
#endif
bool cellular_connect(const tracker_config_t *config,bool prefer_lte)
{
    int64_t started=esp_timer_get_time();
#ifdef TRACKER_CMUX
    cellular_check_live(config);
    if(cellular_keep_live(config)) {
        if(!modem_session_allowed(config->roaming)) {
            ESP_LOGW("cellular","CMUX registration lost or roaming disallowed");
            cellular_disconnect();
            return false;
        }
        ESP_LOGI("cellular","CMUX reusing PPP count=%u",++reuse_count);
        return true;
    }
    live_revision=config->revision;reuse_count=0;
#endif
    if(!netif) {
        ESP_ERROR_CHECK(esp_netif_init());
        esp_err_t error=esp_event_loop_create_default();if(error!=ESP_OK && error!=ESP_ERR_INVALID_STATE)return false;
        events=xEventGroupCreate();if(!events)return false;
        esp_netif_config_t defaults=ESP_NETIF_DEFAULT_PPP();netif=esp_netif_new(&defaults);if(!netif)return false;
        esp_netif_driver_ifconfig_t driver={.handle=netif,.transmit=transmit};
        ESP_ERROR_CHECK(esp_netif_set_driver_config(netif,&driver));
        ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,ESP_EVENT_ANY_ID,event,NULL));
        ESP_ERROR_CHECK(esp_event_handler_register(NETIF_PPP_STATUS,ESP_EVENT_ANY_ID,event,NULL));
        esp_netif_ppp_config_t ppp={.ppp_error_event_enabled=true};ESP_ERROR_CHECK(esp_netif_ppp_set_params(netif,&ppp));
    }
    ESP_ERROR_CHECK(esp_netif_ppp_set_auth(netif,config->apn_user[0]?NETIF_PPP_AUTHTYPE_PAP:NETIF_PPP_AUTHTYPE_NONE,config->apn_user,config->apn_pass));
    ESP_LOGI("timing","stage=ppp_setup ms=%llu",(unsigned long long)((esp_timer_get_time()-started)/1000));
    if(!modem_data_begin(config,prefer_lte))return false;
    started=esp_timer_get_time();
    xEventGroupClearBits(events,CONNECTED|CLOSED|RX_STOPPED);atomic_store(&receiving,true);
    if(xTaskCreate(reader,"ppp_uart",4096,NULL,5,NULL)!=pdPASS) {atomic_store(&receiving,false);modem_data_end();return false;}
    esp_netif_action_start(netif,NULL,0,NULL);
    EventBits_t bits=xEventGroupWaitBits(events,CONNECTED|CLOSED,pdFALSE,pdFALSE,pdMS_TO_TICKS(45000));
    ESP_LOGI("timing","stage=ppp_negotiation ms=%llu ok=%u",(unsigned long long)((esp_timer_get_time()-started)/1000),(bits&CONNECTED)!=0);
    if(bits&CONNECTED)return true;
    cellular_disconnect();return false;
}
void cellular_disconnect(void)
{
    device_tls_close();
    if(!netif || !atomic_load(&receiving))return;
    int64_t started=esp_timer_get_time();
    esp_netif_action_stop(netif,NULL,0,NULL);
    xEventGroupWaitBits(events,CLOSED,pdFALSE,pdFALSE,pdMS_TO_TICKS(8000));
    ESP_LOGI("timing","stage=ppp_stop ms=%llu",(unsigned long long)((esp_timer_get_time()-started)/1000));
    started=esp_timer_get_time();
    atomic_store(&receiving,false);
    xEventGroupWaitBits(events,RX_STOPPED,pdFALSE,pdFALSE,portMAX_DELAY);
    ESP_LOGI("timing","stage=ppp_rx_stop ms=%llu",(unsigned long long)((esp_timer_get_time()-started)/1000));
    modem_data_end();
}
