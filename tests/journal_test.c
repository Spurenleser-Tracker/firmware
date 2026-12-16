#include "status_led.h"
void status_led_set(status_led_flag_t flag, bool enabled) {(void)flag;(void)enabled;}
#include "journal_platform.h"
#include "storage.h"
#include "flash_ring.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned char memory[8192];
static esp_partition_t part={sizeof(memory),false};
static bool sd_available,fail_sd,missing_flash;
static unsigned writes;
const char *esp_err_to_name(esp_err_t e){(void)e;return "test error";}
void esp_fill_random(void *p,size_t n){memset(p,42,n);}
int64_t esp_timer_get_time(void){return 123000;}
esp_err_t esp_read_mac(uint8_t *p,int t){(void)t;memset(p,1,6);return ESP_OK;}
const esp_partition_t *esp_partition_find_first(int t,int s,const char *n)
{assert(t==1 && s==0x40 && !strcmp(n,"telemetry"));return missing_flash?NULL:&part;}
esp_err_t esp_partition_read(const esp_partition_t *p,size_t o,void *d,size_t n)
{assert(p==&part && o+n<=sizeof(memory));memcpy(d,memory+o,n);return ESP_OK;}
esp_err_t esp_partition_write(const esp_partition_t *p,size_t o,const void *d,size_t n)
{assert(p==&part && o+n<=sizeof(memory));const unsigned char *b=d;for(size_t i=0;i<n;i++){assert((memory[o+i]&b[i])==b[i]);memory[o+i]&=b[i];}writes++;return ESP_OK;}
esp_err_t esp_partition_erase_range(const esp_partition_t *p,size_t o,size_t n)
{assert(p==&part && o+n<=sizeof(memory));memset(memory+o,255,n);return ESP_OK;}
esp_err_t spi_bus_initialize(int h,const spi_bus_config_t *b,int d){(void)h;(void)b;(void)d;return ESP_OK;}
esp_err_t spi_bus_free(int h){(void)h;return ESP_OK;}
esp_err_t esp_vfs_fat_sdspi_mount(const char *p,const sdmmc_host_t *h,const sdspi_device_config_t *s,const esp_vfs_fat_sdmmc_mount_config_t *m,sdmmc_card_t **c)
{(void)p;(void)h;(void)s;(void)c;assert(!m->format_if_mount_failed);return sd_available?ESP_OK:ESP_FAIL;}
FILE *test_fopen(const char *path,const char *mode)
{assert(strstr(path,"/sd/track-") && !strcmp(mode,"wx"));return tmpfile();}
int test_fsync(int fd){(void)fd;return fail_sd?-1:0;}
int main(int argc,char **argv)
{
    assert(argc==2);memset(memory,255,sizeof(memory));
    sd_available=!strcmp(argv[1],"sd") || !strcmp(argv[1],"failover");
    missing_flash=!strcmp(argv[1],"none");
    assert((journal_mount()==ESP_OK)==!missing_flash);
    assert(!strcmp(journal_backend(),sd_available?"sd":missing_flash?"none":"flash"));
    assert(journal_append("device","boot",NULL,"{}")!=missing_flash);
    if(sd_available) assert(!writes);
    if(!strcmp(argv[1],"failover")) {
        fail_sd=true;assert(journal_append("gnss","position","20261202220000.000","{\"latitude\":52.0}"));
        assert(!strcmp(journal_backend(),"flash") && writes);
        assert(strstr((const char *)memory+512+8,"\"seq\":1"));
    }
    if(!sd_available && !missing_flash) assert(writes);
    printf("Journal backend test passed: %s\n",argv[1]);
}
