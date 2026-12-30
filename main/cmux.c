#ifdef TRACKER_TCALL
#include "cmux.h"
#include "cmux_frame.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/stream_buffer.h"
#include "freertos/event_groups.h"
#include <stdatomic.h>

static StreamBufferHandle_t input[3];
static EventGroupHandle_t flags;
static atomic_bool running;
static mux_parser_t parser;
enum { STOPPED=8, DROPPED=16 };

static bool frame(unsigned channel,uint8_t control,const void *payload,size_t len)
{
    uint8_t bytes[MUX_TX_SIZE+6];
    size_t n=mux_encode(bytes,channel,control,payload,len);
    // One driver call holds the UART TX lock for the entire frame.
    return n && uart_write_bytes(UART_NUM_1,bytes,n)==(int)n;
}
static void route(unsigned channel,uint8_t control,uint8_t *payload,size_t len)
{
    if(channel>2)return;
    if((control&0xef)==(MUX_UA&0xef)) {
        xEventGroupSetBits(flags,1u<<channel);
    } else if((control&0xef)==MUX_UIH && len) {
        if(channel==0) {
            // Acknowledge modem status and test commands on the control channel.
            if((payload[0]==0xe3 || payload[0]==0x23) && len<=MUX_TX_SIZE) {
                payload[0]&=~2u;
                frame(0,MUX_UIH,payload,len);
            }
        } else if(xStreamBufferSend(input[channel],payload,len,0)!=len)
            xEventGroupSetBits(flags,DROPPED);
    }
}
static void pump(void *arg)
{
    (void)arg;
    uint8_t raw[256];
    while(atomic_load(&running)) {
        int n=uart_read_bytes(UART_NUM_1,raw,sizeof(raw),pdMS_TO_TICKS(20));
        for(int i=0;i<n;i++)mux_byte(&parser,raw[i],route);
    }
    xEventGroupSetBits(flags,STOPPED);
    vTaskDelete(NULL);
}
bool cmux_prepare(void)
{
    if(!flags)flags=xEventGroupCreate();
    if(!input[MUX_AT])input[MUX_AT]=xStreamBufferCreate(2048,1);
    if(!input[MUX_DATA])input[MUX_DATA]=xStreamBufferCreate(4096,1);
    return flags && input[MUX_AT] && input[MUX_DATA];
}
bool cmux_active(void){return atomic_load(&running);}
int cmux_read(unsigned channel,void *buf,size_t len,unsigned ms)
{
    return xStreamBufferReceive(input[channel],buf,len,pdMS_TO_TICKS(ms));
}
int cmux_write(unsigned channel,const void *buf,size_t len)
{
    const uint8_t *p=buf;
    size_t left=len;
    while(left) {
        size_t n=left>MUX_TX_SIZE?MUX_TX_SIZE:left;
        if(!frame(channel,MUX_UIH,p,n))return -1;
        p+=n;left-=n;
    }
    return (int)len;
}
bool cmux_open(void)
{
    parser.used=0;
    xStreamBufferReset(input[MUX_AT]);xStreamBufferReset(input[MUX_DATA]);
    xEventGroupClearBits(flags,7|STOPPED|DROPPED);
    atomic_store(&running,true);
    if(xTaskCreate(pump,"cmux_rx",3072,NULL,6,NULL)!=pdPASS) {
        atomic_store(&running,false);return false;
    }
    for(unsigned ch=0;ch<=2;ch++) {
        unsigned bit=1u<<ch;
        for(int i=0;i<3;i++) {
            frame(ch,MUX_SABM,NULL,0);
            if(xEventGroupWaitBits(flags,bit,pdFALSE,pdFALSE,pdMS_TO_TICKS(500))&bit)break;
        }
        if(!(xEventGroupGetBits(flags)&bit)) {
            ESP_LOGW("cellular","CMUX no UA channel=%u",ch);return false;
        }
    }
    ESP_LOGI("cellular","CMUX open PPP=1 AT=2");
    return true;
}
// ESP32 reset does not reset a separately powered modem. Close any inherited
// virtual channels before issuing plain AT commands or toggling PWRKEY.
void cmux_escape(void)
{
    frame(2,MUX_DISC,NULL,0);frame(1,MUX_DISC,NULL,0);
    const uint8_t close_down[]={0xc3,1};
    frame(0,MUX_UIH,close_down,sizeof(close_down));
    vTaskDelay(pdMS_TO_TICKS(500));
}
void cmux_close(void)
{
    if(!cmux_active())return;
    if(xEventGroupGetBits(flags)&DROPPED)ESP_LOGW("cellular","CMUX input overflow");
    cmux_escape();
    atomic_store(&running,false);
    xEventGroupWaitBits(flags,STOPPED,pdFALSE,pdFALSE,portMAX_DELAY);
}
#endif
