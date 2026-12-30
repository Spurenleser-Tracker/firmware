#include "status_led.h"
#include "device_tls.h"
#include "ota.h"
#include "battery.h"
#include "cellular.h"
#include "firmware_identity.h"
#include "ota_policy.h"
#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_app_format.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "cJSON.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define IMAGE_PREFIX (sizeof(esp_image_header_t)+sizeof(esp_image_segment_header_t)+sizeof(esp_app_desc_t)+sizeof(firmware_compatibility_t))
#define DOWNLOAD_BUDGET_US 600000000LL
static RTC_DATA_ATTR time_t last_manifest_attempt;
static atomic_bool unconfirmed;
static esp_timer_handle_t startup_timer;
static esp_timer_handle_t operation_timer;
static atomic_bool operation_active;

static void operation_expired(void *arg)
{
    (void)arg;
    if(atomic_load(&operation_active)) {
        ESP_LOGE("ota","Aborted: reason=deadline; restarting stalled operation");
        esp_restart();
    }
}
static bool operation_start(uint64_t budget_us)
{
    esp_timer_create_args_t options={.callback=operation_expired,.name="ota_deadline"};
    if(esp_timer_create(&options,&operation_timer)!=ESP_OK)return false;
    atomic_store(&operation_active,true);
    if(esp_timer_start_once(operation_timer,budget_us)==ESP_OK)return true;
    atomic_store(&operation_active,false);
    esp_timer_delete(operation_timer);operation_timer=NULL;return false;
}
static void operation_stop(void)
{
    atomic_store(&operation_active,false);
    if(operation_timer){esp_timer_stop(operation_timer);esp_timer_delete(operation_timer);operation_timer=NULL;}
}

static bool safe_power(void)
{
    power_reading_t reading=battery_read();
#ifdef TRACKER_TCALL
    return reading.source==POWER_SOURCE_EXTERNAL;
#else
    return reading.measurement_valid && (reading.source==POWER_SOURCE_EXTERNAL ||
        (reading.source==POWER_SOURCE_BATTERY && reading.percent>70 && reading.percent<=100));
#endif
}
static void startup_expired(void *arg)
{
    (void)arg;
    if(atomic_load(&unconfirmed))esp_restart();
}
void ota_boot_check(void)
{
    const esp_partition_t *running=esp_ota_get_running_partition();
    esp_ota_img_states_t state=ESP_OTA_IMG_UNDEFINED;
    if(running && esp_ota_get_state_partition(running,&state)==ESP_OK && state==ESP_OTA_IMG_PENDING_VERIFY) {
        atomic_store(&unconfirmed,true);
        esp_timer_create_args_t options={.callback=startup_expired,.name="ota_startup"};
        if(esp_timer_create(&options,&startup_timer)!=ESP_OK || esp_timer_start_once(startup_timer,180000000)!=ESP_OK)esp_restart();
    }
    nvs_handle_t cache;
    if(nvs_open("ota",NVS_READWRITE,&cache)!=ESP_OK)return;
    uint32_t target=0,address=0;uint8_t armed=0;
    if(atomic_load(&unconfirmed) && nvs_get_u32(cache,"pending",&target)==ESP_OK && target==TRACKER_FIRMWARE_RELEASE) {
        nvs_set_u8(cache,"armed",1);nvs_commit(cache);
    }
    nvs_get_u8(cache,"armed",&armed);
    if(nvs_get_u32(cache,"pending",&target)==ESP_OK && target!=TRACKER_FIRMWARE_RELEASE && armed &&
       nvs_get_u32(cache,"partition",&address)==ESP_OK) {
        const esp_partition_t *partition=NULL;
        esp_partition_iterator_t iterator=esp_partition_find(ESP_PARTITION_TYPE_APP,ESP_PARTITION_SUBTYPE_ANY,NULL);
        while(iterator) {
            partition=esp_partition_get(iterator);
            if(partition->address==address)break;
            iterator=esp_partition_next(iterator);
        }
        if(iterator) {
            esp_ota_img_states_t previous=ESP_OTA_IMG_UNDEFINED;
            if(esp_ota_get_state_partition(partition,&previous)==ESP_OK &&
               (previous==ESP_OTA_IMG_ABORTED || previous==ESP_OTA_IMG_INVALID)) {
                if(nvs_set_u32(cache,"failed",target)==ESP_OK && nvs_commit(cache)==ESP_OK) {
                    nvs_erase_key(cache,"pending");nvs_erase_key(cache,"partition");nvs_erase_key(cache,"armed");nvs_commit(cache);
                }
            }
            esp_partition_iterator_release(iterator);
        }
    }
    nvs_close(cache);
}
void ota_confirm_running(bool diagnostics_ok)
{
    if(!atomic_load(&unconfirmed))return;
    if(!diagnostics_ok) {
        esp_ota_mark_app_invalid_rollback_and_reboot();
        esp_restart();
    }
    if(esp_ota_mark_app_valid_cancel_rollback()!=ESP_OK)return;
    atomic_store(&unconfirmed,false);
    if(startup_timer){esp_timer_stop(startup_timer);esp_timer_delete(startup_timer);startup_timer=NULL;}
    nvs_handle_t cache;
    if(nvs_open("ota",NVS_READWRITE,&cache)==ESP_OK) {
        nvs_erase_key(cache,"pending");nvs_erase_key(cache,"partition");nvs_erase_key(cache,"armed");nvs_commit(cache);nvs_close(cache);
    }
    ESP_LOGI("ota","Running firmware confirmed after startup diagnostics");
}
typedef struct {
    int64_t started,read_us;
    long long open_ms,write_ms,headers_ms;
    size_t request_bytes,response_bytes;
    int status,error;
    bool transport_failed;
} stream_timing_t;

static void log_http(const char *request,const stream_timing_t *timing)
{
    ESP_LOGI("http_timing","request=%s open_ms=%lld request_body_ms=%lld fetch_headers_ms=%lld body_read_ms=%lld total_ms=%lld request_bytes=%zu response_bytes=%zu status=%d error=%d",
        request,timing->open_ms,timing->write_ms,timing->headers_ms,(long long)(timing->read_us/1000),
        (long long)((esp_timer_get_time()-timing->started)/1000),timing->request_bytes,timing->response_bytes,timing->status,timing->error);
}

static void log_stage(const char *stage,int64_t started)
{
    ESP_LOGI("timing","stage=%s ms=%lld",stage,(long long)((esp_timer_get_time()-started)/1000));
}

static int read_timed(esp_http_client_handle_t client,char *buffer,size_t length,stream_timing_t *timing)
{
    int64_t started=esp_timer_get_time();
    int count=esp_http_client_read(client,buffer,length);
    timing->read_us+=esp_timer_get_time()-started;
    if(count>0)timing->response_bytes+=(size_t)count;
    else if(count<0){timing->error=count;timing->transport_failed=true;}
    return count;
}

static esp_http_client_handle_t request_open(const char *url,const char *authorization,const char *body,stream_timing_t *timing)
{
    *timing=(stream_timing_t){.started=esp_timer_get_time(),.open_ms=-1,.write_ms=-1,.headers_ms=-1,.status=-1,.request_bytes=body?strlen(body):0};
    esp_http_client_config_t options={.url=url,.method=body?HTTP_METHOD_POST:HTTP_METHOD_GET,.timeout_ms=15000,
        .crt_bundle_attach=esp_crt_bundle_attach,.disable_auto_redirect=true,.buffer_size=2048,.buffer_size_tx=1024,
        .transport_type=HTTP_TRANSPORT_OVER_SSL};
    esp_http_client_handle_t client=esp_http_client_init(&options);
    if(!client){timing->error=ESP_FAIL;return NULL;}
    esp_http_client_set_header(client,"Authorization",authorization);
    if(body)esp_http_client_set_header(client,"Content-Type","application/json");
    int length=(int)timing->request_bytes;
    const char *phase="connect";
    int64_t started=esp_timer_get_time();
    timing->error=esp_http_client_open(client,length);
    timing->open_ms=(esp_timer_get_time()-started)/1000;
    bool ok=timing->error==ESP_OK;
    timing->transport_failed=!ok;
    if(ok && body) {
        phase="request_body";
        started=esp_timer_get_time();
        int sent=esp_http_client_write(client,body,length);
        timing->write_ms=(esp_timer_get_time()-started)/1000;
        ok=sent==length;
        if(!ok){timing->error=sent<0?sent:ESP_FAIL;timing->transport_failed=true;}
    }
    if(ok) {
        phase="response_headers";
        started=esp_timer_get_time();
        int64_t content_length=esp_http_client_fetch_headers(client);
        timing->headers_ms=(esp_timer_get_time()-started)/1000;
        ok=content_length>=0;
        if(!ok){timing->error=(int)content_length;timing->transport_failed=true;}
        int status=esp_http_client_get_status_code(client);
        timing->status=status;
        if(status>=100 && (status<200 || status>=300))timing->transport_failed=false;
        ESP_LOGI("ota","%s response HTTP=%d",body?"Manifest":"Image",status);
        if(ok && body && status==204){esp_http_client_cleanup(client);return NULL;}
        ok=ok && status==200;
    }
    if(!ok){ESP_LOGW("ota","Request ended: phase=%s reason=network_or_http",phase);esp_http_client_cleanup(client);return NULL;}
    return client;
}
static bool image_identity(const unsigned char *prefix,const manifest_t *manifest)
{
    esp_image_header_t image;esp_app_desc_t description;firmware_compatibility_t compatibility;
    esp_image_segment_header_t segment;
    memcpy(&image,prefix,sizeof(image));
    memcpy(&segment,prefix+sizeof(image),sizeof(segment));
    memcpy(&description,prefix+sizeof(image)+sizeof(segment),sizeof(description));
    memcpy(&compatibility,prefix+sizeof(image)+sizeof(segment)+sizeof(description),sizeof(compatibility));
    return image.magic==ESP_IMAGE_HEADER_MAGIC && image.chip_id==ESP_CHIP_ID_ESP32 && image.segment_count>0 &&
        segment.data_len>=sizeof(description)+sizeof(compatibility) && compatibility_matches(&compatibility,manifest->release) &&
        description.magic_word==ESP_APP_DESC_MAGIC_WORD &&
        memchr(description.project_name,0,sizeof(description.project_name)) &&
        memchr(description.version,0,sizeof(description.version)) &&
        !strcmp(description.project_name,TRACKER_PROJECT_NAME) && !strcmp(description.version,manifest->version);
}
static bool download(const char *url,const char *authorization,const manifest_t *manifest,const esp_partition_t *partition,nvs_handle_t cache)
{
    int64_t started=esp_timer_get_time();
    ESP_LOGI("ota","Starting release=%lu size=%lu",(unsigned long)manifest->release,(unsigned long)manifest->size);
    if(!operation_start(DOWNLOAD_BUDGET_US)){ESP_LOGW("ota","Aborted: reason=deadline_guard");log_stage("ota_download",started);return true;}
    status_led_set(STATUS_LED_OTA_ERROR,false);
    status_led_set(STATUS_LED_OTA,true);
    int64_t deadline=esp_timer_get_time()+DOWNLOAD_BUDGET_US;
    stream_timing_t timing;
    esp_http_client_handle_t client=request_open(url,authorization,NULL,&timing);
    if(!client){status_led_set(STATUS_LED_OTA,false);status_led_set(STATUS_LED_OTA_ERROR,true);operation_stop();log_http("ota_image",&timing);log_stage("ota_download",started);return !timing.transport_failed;}
    unsigned char *buffer=malloc(4096);
    esp_ota_handle_t ota=0;bool begun=false;
    const char *reason=buffer?NULL:"memory";
    psa_hash_operation_t hash=PSA_HASH_OPERATION_INIT;
    size_t total=0,prefix=0,next_progress=65536;
    if(!reason && (psa_crypto_init()!=PSA_SUCCESS || psa_hash_setup(&hash,PSA_ALG_SHA_256)!=PSA_SUCCESS))reason="hash";
    while(!reason && prefix<IMAGE_PREFIX) {
        int count=read_timed(client,(char *)buffer+prefix,IMAGE_PREFIX-prefix,&timing);
        if(esp_timer_get_time()>=deadline)reason="deadline";
        else if(count<=0)reason=count<0 || !esp_http_client_is_complete_data_received(client)?"network_prefix":"size";
        else prefix+=(size_t)count;
    }
    if(!reason && !image_identity(buffer,manifest))reason="identity";
    if(!reason && !safe_power())reason="power";
    if(!reason) {
        ESP_LOGI("ota","Image prefix validated; release=%lu",(unsigned long)manifest->release);
        begun=esp_ota_begin(partition,OTA_WITH_SEQUENTIAL_WRITES,&ota)==ESP_OK;
        if(!begun)reason="write_begin";
    }
    size_t count=prefix;
    while(!reason) {
        if(total+count>manifest->size){reason="size";break;}
        if(esp_timer_get_time()>=deadline){reason="deadline";break;}
        if(!safe_power()){reason="power";break;}
        if(psa_hash_update(&hash,buffer,count)!=PSA_SUCCESS){reason="hash";break;}
        if(esp_ota_write(ota,buffer,count)!=ESP_OK){reason="write";break;}
        total+=count;
        if(total>=next_progress || total==manifest->size) {
            ESP_LOGI("ota","Written %lu/%lu bytes",(unsigned long)total,(unsigned long)manifest->size);
            next_progress=(total/65536+1)*65536;
        }
        if(total==manifest->size)break;
        int received=read_timed(client,(char *)buffer,4096,&timing);
        if(received<=0){reason=received<0 || !esp_http_client_is_complete_data_received(client)?"network_body":"size";break;}
        count=(size_t)received;
    }
    if(!reason) {
        int extra=read_timed(client,(char *)buffer,1,&timing);
        if(esp_timer_get_time()>=deadline)reason="deadline";
        else if(extra>0 || total!=manifest->size)reason="size";
        else if(extra<0 || !esp_http_client_is_complete_data_received(client))reason="network_body";
    }
    log_http("ota_image",&timing);
    unsigned char digest[32];size_t written=0;char hex[65];
    if(!reason && (psa_hash_finish(&hash,digest,sizeof(digest),&written)!=PSA_SUCCESS || written!=32))reason="hash";
    if(!reason) {
        for(unsigned i=0;i<32;i++)snprintf(hex+i*2,3,"%02x",digest[i]);
        if(strcmp(hex,manifest->sha256))reason="hash";
        else if(!safe_power())reason="power";
    }
    psa_hash_abort(&hash);free(buffer);esp_http_client_cleanup(client);
    if(begun) {
        if(!reason){if(esp_ota_end(ota)!=ESP_OK)reason="write_finalize";begun=false;}
        if(begun)esp_ota_abort(ota);
    }
    if(!reason) {
        ESP_LOGI("ota","Verified image; disconnecting mobile data before boot selection");
        cellular_disconnect();
        if(esp_timer_get_time()>=deadline)reason="deadline";
        else if(!safe_power())reason="power";
    }
    if(!reason && (nvs_set_u8(cache,"armed",0)!=ESP_OK || nvs_set_u32(cache,"pending",manifest->release)!=ESP_OK ||
        nvs_set_u32(cache,"partition",partition->address)!=ESP_OK || nvs_commit(cache)!=ESP_OK))reason="state_write";
    if(!reason && esp_ota_set_boot_partition(partition)!=ESP_OK)reason="boot_selection";
    if(reason) {
        status_led_set(STATUS_LED_OTA,false);status_led_set(STATUS_LED_OTA_ERROR,true);
        ESP_LOGW("ota","Aborted: reason=%s written=%lu/%lu",reason,(unsigned long)total,(unsigned long)manifest->size);
        operation_stop();log_stage("ota_download",started);return strncmp(reason,"network_",8)!=0;
    }
    nvs_set_u8(cache,"armed",1);nvs_commit(cache);
    operation_stop();
    log_stage("ota_download",started);
    ESP_LOGI("ota","Verified firmware release %lu; restarting",(unsigned long)manifest->release);
    esp_restart();
    return true;
}
bool ota_check(const tracker_config_t *config,const char *authorization,bool external_power,int battery_percent)
{
    const char *server=config->server;
    if(!ota_manifest_due(last_manifest_attempt,time(NULL)))return true;
    if(atomic_load(&unconfirmed) || (!external_power && !(battery_percent>70 && battery_percent<=100)) || !safe_power())return true;
    if(strncmp(server,"https://",8) || strlen(server)>=128 || strpbrk(server,"@?#\\\r\n\t "))return true;
    const char *path=strchr(server+8,'/');size_t origin_length=path?(size_t)(path-server):strlen(server);
    if(origin_length<=8)return true;
    const esp_partition_t *partition=esp_ota_get_next_update_partition(NULL);if(!partition)return true;
    nvs_handle_t cache;if(nvs_open("ota",NVS_READWRITE,&cache)!=ESP_OK)return true;
    uint32_t failed=0;nvs_get_u32(cache,"failed",&failed);
    cJSON *root=cJSON_CreateObject();if(!root){nvs_close(cache);return true;}
    cJSON_AddStringToObject(root,"board_id",TRACKER_BOARD_ID);cJSON_AddStringToObject(root,"chip",TRACKER_CHIP);
    cJSON_AddStringToObject(root,"layout_id",TRACKER_LAYOUT_ID);cJSON_AddStringToObject(root,"project_name",TRACKER_PROJECT_NAME);
    cJSON_AddStringToObject(root,"version",TRACKER_FIRMWARE_VERSION);cJSON_AddNumberToObject(root,"release",TRACKER_FIRMWARE_RELEASE);
    cJSON_AddBoolToObject(root,"external_power",external_power);cJSON_AddNumberToObject(root,"battery_percent",battery_percent);
    if(failed)cJSON_AddNumberToObject(root,"failed_release",failed);
    char *body=cJSON_PrintUnformatted(root);cJSON_Delete(root);if(!body){nvs_close(cache);return true;}
    char url[256];size_t end=strlen(server);while(end && server[end-1]=='/')end--;
    snprintf(url,sizeof(url),"%.*s/v1/device/firmware/check",(int)end,server);
    if(!operation_start(45000000)){free(body);nvs_close(cache);return true;}
    device_tls_close();
    last_manifest_attempt=time(NULL);
    ESP_LOGI("ota","Checking update; current release=%u",TRACKER_FIRMWARE_RELEASE);
    int64_t started=esp_timer_get_time();
    int64_t deadline=started+45000000;
    stream_timing_t timing;
    esp_http_client_handle_t client=request_open(url,authorization,body,&timing);free(body);
    char *response=calloc(1,3072);size_t length=0;bool ok=client && response;
    while(ok && length<3071) {
        int count=read_timed(client,response+length,3071-length,&timing);
        if(count<0 || esp_timer_get_time()>=deadline){ok=false;break;}
        if(count==0)break;
        length+=(size_t)count;
    }
    bool transport_ok=!timing.transport_failed;
    if(client && response && length<3071 && !esp_http_client_is_complete_data_received(client))transport_ok=false;
    log_http("ota_manifest",&timing);
    manifest_t manifest={0};
    if(ok)ok=length<3071 && esp_http_client_is_complete_data_received(client) && manifest_parse(response,&manifest,partition->size,IMAGE_PREFIX,failed);
    if(ok && !ota_signature_verify(manifest.sha256,manifest.signature)) {
        ESP_LOGW("ota","Manifest signature rejected");ok=false;
    }
    if(client)esp_http_client_cleanup(client);
    free(response);
    operation_stop();
    log_stage("ota_manifest_check",started);
    if(!ok && client)ESP_LOGW("ota","Manifest rejected: reason=network_signature_identity_or_deadline bytes=%lu",(unsigned long)length);
    if(ok) {
        snprintf(url,sizeof(url),"%.*s%s",(int)origin_length,server,manifest.path);
        if(safe_power())transport_ok=download(url,authorization,&manifest,partition,cache);
    }
    nvs_close(cache);
    return transport_ok;
}
