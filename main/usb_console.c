#include "usb_console.h"
#include <stdlib.h>
#include "runtime.h"
#include "driver/uart.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <stdio.h>
#include <string.h>

static void usb_console(void *arg)
{
    (void)arg;
    char line[TRACKER_COMMAND_SIZE+18],reply[512];
    size_t used=0;
    bool discard=false;
    for(;;) {
        unsigned char c;
        if(uart_read_bytes(UART_NUM_0,&c,1,portMAX_DELAY)!=1)continue;
        if(c=='\r' || c=='\n') {
            if(discard)printf("\nUSB ERR INVALID_FRAME\n");
            else if(used>4 && !memcmp(line,"USB ",4)) {
                line[used]=0;
                runtime_usb(line+4,reply,sizeof(reply));
                printf("\nUSB %s\n",reply);
            }
            used=0;
            discard=false;
        } else if(c<32 || c>126 || used==sizeof(line)-1)discard=true;
        else if(!discard)line[used++]=(char)c;
    }
}

void usb_console_start(void)
{
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0,2048,0,0,NULL,0));
    if(xTaskCreate(usb_console,"usb_console",12288,NULL,3,NULL)!=pdPASS)abort();
}
