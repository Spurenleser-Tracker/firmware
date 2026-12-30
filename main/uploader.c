#include "status_led.h"
#include "uploader.h"
#include "cloud.h"
#include "esp_mac.h"
#include "ota.h"
#include "runtime.h"
#include "device_link.h"
#include "device_tls.h"
#include "cellular.h"
#include "esp_http_client.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "esp_log.h"
#include "nvs.h"
#include "cJSON.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
#include <time.h>

static atomic_int last_status;
int uploader_last_status(void) {return atomic_load(&last_status);}
typedef struct {
    char data[1024];
    size_t used;
    bool overflow;
} reply_t;

static void log_stage(const char *stage,int64_t start)
{
    ESP_LOGI("timing","stage=%s ms=%lld",stage,(long long)((esp_timer_get_time()-start)/1000));
}

static esp_err_t receive(esp_http_client_event_t *event)
{
    reply_t *reply=event->user_data;
    if(event->event_id==HTTP_EVENT_ON_DATA && event->data_len>0) {
        if(reply->used+event->data_len>=sizeof(reply->data)){reply->overflow=true;return ESP_FAIL;}
        memcpy(reply->data+reply->used,event->data,event->data_len);
        reply->used+=event->data_len;
        reply->data[reply->used]=0;
    }
    return ESP_OK;
}

static int registration(const char *url,const char *authorization,const char *body,reply_t *reply)
{
    esp_http_client_config_t options={.url=url,.method=HTTP_METHOD_POST,.timeout_ms=25000,.crt_bundle_attach=esp_crt_bundle_attach,
        .event_handler=receive,.user_data=reply,.disable_auto_redirect=true,.buffer_size=2048,.buffer_size_tx=1024};
    esp_http_client_handle_t client=esp_http_client_init(&options);
    if(!client)return LINK_MEMORY;
    esp_err_t error=esp_http_client_set_header(client,"Authorization",authorization);
    if(error==ESP_OK)error=esp_http_client_set_header(client,"Content-Type","application/json");
    if(error==ESP_OK)error=esp_http_client_set_post_field(client,body,strlen(body));
    if(error==ESP_OK)error=esp_http_client_perform(client);
    int status=esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    if(reply->overflow)return LINK_INVALID;
    if(error!=ESP_OK && status<400)return LINK_IO;
    return status;
}

typedef struct {char server[128];char id[25];char result[1025];uint8_t pending;} remote_result_t;
static bool persist(nvs_handle_t cache,const remote_result_t *saved)
{
    return nvs_set_blob(cache,"last",saved,sizeof(*saved))==ESP_OK && nvs_commit(cache)==ESP_OK;
}

static int command_exchange(const char *server,const char *token,const device_command_t *command)
{
    nvs_handle_t cache;
    if(nvs_open("remote_cmd",NVS_READWRITE,&cache)!=ESP_OK)return LINK_MEMORY;
    remote_result_t saved={0};
    size_t n=sizeof(saved);
    esp_err_t read=nvs_get_blob(cache,"last",&saved,&n);
    int status=204;
    if(read!=ESP_OK && read!=ESP_ERR_NVS_NOT_FOUND){status=LINK_MEMORY;goto done;}
    if(read==ESP_OK && n==128+25+513)saved.pending=1;
    else if(read!=ESP_OK || n!=sizeof(saved))memset(&saved,0,sizeof(saved));
    saved.server[127]=0;saved.id[24]=0;saved.result[1024]=0;
    if(command) {
        if(strcmp(saved.id,command->id) || strcmp(saved.server,server)) {
            memset(&saved,0,sizeof(saved));
            strcpy(saved.server,server);
            strcpy(saved.id,command->id);
            saved.pending=1;
            strcpy(saved.result,"ERR EXECUTION_INTERRUPTED");
            if(!persist(cache,&saved)){status=LINK_MEMORY;goto done;}
            runtime_server(command->text,saved.result,sizeof(saved.result));
            if(!persist(cache,&saved)){status=LINK_MEMORY;goto done;}
        }
    } else if(!saved.pending || strcmp(saved.server,server))goto done;
    status=device_result(server,token,saved.id,saved.result);
    if(status==204 || status==409 || status==404) {
        saved.pending=0;
        status=persist(cache,&saved)?204:LINK_MEMORY;
    }
done:
    nvs_close(cache);
    return status;
}

static void failure(upload_result_t *report,int status)
{
    report->kind=status==LINK_IO?UPLOAD_TRANSPORT_FAILED:status==LINK_MEMORY?UPLOAD_STORAGE_FAILED:UPLOAD_HTTP_FAILED;
    report->http_status=status>0?status:0;
    atomic_store(&last_status,status);
}

static upload_result_t upload_attempt(const tracker_config_t *config,bool prefer_lte)
{
    int64_t started=esp_timer_get_time();
    upload_result_t report={.kind=UPLOAD_SKIPPED};
    if(!config->phones[0][0] || !config->apn[0] || strncmp(config->server,"https://",8) || time(NULL)<1735689600)return report;
    char token[128];
    if(!cloud_token(token,sizeof(token)))return report;
    upload_batch_t *batch=calloc(1,sizeof(*batch));
    if(!batch){report.kind=UPLOAD_STORAGE_FAILED;return report;}
    int64_t stage=esp_timer_get_time();
    bool connected=cellular_connect(config,prefer_lte);
    log_stage("cellular_connect",stage);
    if(!connected) {
        atomic_store(&last_status,-1);report.kind=UPLOAD_CONNECT_FAILED;
        free(batch);log_stage("uploader_attempt",started);return report;
    }
    report.kind=UPLOAD_SUCCESS;
    char authorization[136];
    size_t end=strlen(config->server);while(end && config->server[end-1]=='/')end--;
    snprintf(authorization,sizeof(authorization),"Bearer %s",token);
    if(cloud_automatic() && !cloud_claimed()) {
        uint8_t mac[6];char id[13],registration_url[180],body[160];
        if(esp_read_mac(mac,ESP_MAC_WIFI_STA)!=ESP_OK){report.kind=UPLOAD_STORAGE_FAILED;goto disconnect;}
        for(unsigned i=0;i<6;i++)snprintf(id+i*2,3,"%02x",mac[i]);
        snprintf(registration_url,sizeof(registration_url),"%.*s/v1/device/register",(int)end,config->server);
        snprintf(body,sizeof(body),"{\"device_id\":\"%s\",\"claim_code\":\"%s\"}",id,cloud_claim_code());
        reply_t reply={0};
        int status=registration(registration_url,authorization,body,&reply);
        memset(body,0,sizeof(body));atomic_store(&last_status,status);report.http_status=status;
        if(status!=200){failure(&report,status);goto disconnect;}
        cJSON *root=cJSON_Parse(reply.data),*linked=cJSON_GetObjectItemCaseSensitive(root,"claimed"),*identity=cJSON_GetObjectItemCaseSensitive(root,"device_id");
        bool valid=cJSON_IsBool(linked) && cJSON_IsString(identity) && !strcmp(identity->valuestring,id);
        bool is_claimed=cJSON_IsTrue(linked);cJSON_Delete(root);
        if(!valid){report.kind=UPLOAD_HTTP_FAILED;goto disconnect;}
        if(!cloud_confirm(is_claimed)){report.kind=UPLOAD_STORAGE_FAILED;goto disconnect;}
        if(!is_claimed)goto disconnect;
    }
    int64_t deadline=esp_timer_get_time()+35000000;
    int status=command_exchange(config->server,token,NULL);
    if(status!=204){failure(&report,status);goto disconnect;}
    runtime_settings_report_poll();
    for(unsigned attempt=0;attempt<8;attempt++) {
        stage=esp_timer_get_time();
        bool has_batch=upload_queue_read(config->server,batch);
        log_stage("queue_read",stage);
        if(!has_batch && attempt)break;
        uint8_t digest[TELEMETRY_ACK_SIZE];
        if(has_batch && !telemetry_encode(batch,digest)){report.kind=UPLOAD_STORAGE_FAILED;break;}
        device_command_t command={0};
        status=device_sync(config->server,token,has_batch?batch:NULL,has_batch?digest:NULL,attempt?NULL:&command);
        if(status!=200 && status!=204){failure(&report,status);break;}
        atomic_store(&last_status,status);
        if(has_batch) {
            report.http_status=status;
            stage=esp_timer_get_time();
            if(!upload_queue_ack(batch)){report.kind=UPLOAD_STORAGE_FAILED;break;}
            log_stage("ack_persist",stage);
            report.acknowledged+=batch->count;
            status_led_acknowledged();
            ESP_LOGI("upload","Server acknowledged %u events",batch->count);
        }
        if(command.id[0]) {
            status=command_exchange(config->server,token,&command);
            if(status!=204){failure(&report,status);break;}
            runtime_settings_report_poll();
        }
        if(esp_timer_get_time()>=deadline || (!has_batch && !command.id[0]))break;
    }
    if(report.kind!=UPLOAD_SUCCESS)goto disconnect;
#ifndef TRACKER_CMUX
    device_tls_close();
#else
    if(!cellular_keep_live(config))device_tls_close();
#endif
    bool external_power;int battery_percent;
    runtime_power(&external_power,&battery_percent);
    stage=esp_timer_get_time();
    if(!ota_check(config,authorization,external_power,battery_percent))
        ESP_LOGW("ota","Update transport failed; retry at the next hourly check");
    log_stage("ota_check",stage);
disconnect:
    if(report.kind==UPLOAD_TRANSPORT_FAILED)atomic_store(&last_status,-2);
    memset(token,0,sizeof(token));memset(authorization,0,sizeof(authorization));
    stage=esp_timer_get_time();
#ifdef TRACKER_CMUX
    if(report.kind!=UPLOAD_SUCCESS || !cellular_keep_live(config))
#endif
        cellular_disconnect();
    log_stage("cellular_disconnect",stage);
    free(batch);
    log_stage("uploader_attempt",started);
    return report;
}

upload_result_t uploader_run(const tracker_config_t *config)
{
    int64_t started=esp_timer_get_time();
    upload_result_t result=upload_attempt(config,true);
    if(result.kind==UPLOAD_CONNECT_FAILED || result.kind==UPLOAD_TRANSPORT_FAILED) {
        ESP_LOGW("upload","Data connection or TLS transport failed; retrying exchange once over GSM");
        unsigned acknowledged=result.acknowledged;
        result=upload_attempt(config,false);
        result.acknowledged+=acknowledged;
    }
    log_stage("uploader_total",started);
    return result;
}
