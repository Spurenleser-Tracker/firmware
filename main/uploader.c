#include "status_led.h"
#include "uploader.h"
#include "cloud.h"
#include "esp_mac.h"
#include "ota.h"
#include "runtime.h"
#include "upload_queue.h"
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
    char data[4096];
    size_t used,response_bytes;
    bool overflow,transport_failed;
    int64_t connected,headers_sent,status_received,headers_received,finished;
} reply_t;

static long long elapsed_ms(int64_t start,int64_t end)
{
    return start && end>=start?(end-start)/1000:-1;
}

static void log_stage(const char *stage,int64_t start)
{
    ESP_LOGI("timing","stage=%s ms=%lld",stage,elapsed_ms(start,esp_timer_get_time()));
}

static void log_http(const char *request,const reply_t *reply,int64_t start,size_t request_bytes,int status,esp_err_t error)
{
    int64_t end=esp_timer_get_time();
    ESP_LOGI("http_timing","request=%s connect_ms=%lld request_headers_ms=%lld body_and_status_ms=%lld response_headers_ms=%lld response_body_ms=%lld total_ms=%lld request_bytes=%zu response_bytes=%zu status=%d error=%d overflow=%u",
        request,elapsed_ms(start,reply->connected),elapsed_ms(reply->connected,reply->headers_sent),
        elapsed_ms(reply->headers_sent,reply->status_received),elapsed_ms(reply->status_received,reply->headers_received),
        elapsed_ms(reply->headers_received,reply->finished?reply->finished:end),elapsed_ms(start,end),
        request_bytes,reply->response_bytes,status,(int)error,(unsigned)reply->overflow);
}
static esp_err_t receive(esp_http_client_event_t *event)
{
    reply_t *reply=event->user_data;
    switch(event->event_id) {
    case HTTP_EVENT_ON_CONNECTED: reply->connected=esp_timer_get_time();break;
    case HTTP_EVENT_HEADERS_SENT: reply->headers_sent=esp_timer_get_time();break;
    case HTTP_EVENT_ON_STATUS_CODE: reply->status_received=esp_timer_get_time();break;
    case HTTP_EVENT_ON_HEADERS_COMPLETE: reply->headers_received=esp_timer_get_time();break;
    case HTTP_EVENT_ON_FINISH: reply->finished=esp_timer_get_time();break;
    default: break;
    }
    if(event->event_id==HTTP_EVENT_ON_DATA && event->data_len>0) {
        reply->response_bytes+=(size_t)event->data_len;
        if(reply->used+event->data_len>=sizeof(reply->data)){reply->overflow=true;return ESP_FAIL;}
        memcpy(reply->data+reply->used,event->data,event->data_len);reply->used+=event->data_len;reply->data[reply->used]=0;
    }
    return ESP_OK;
}
static bool acknowledged(const upload_batch_t *batch,const char *response)
{
    cJSON *root=cJSON_Parse(response);if(!root)return false;
    cJSON *accepted=cJSON_GetObjectItemCaseSensitive(root,"accepted");
    bool ok=cJSON_IsArray(accepted) && cJSON_GetArraySize(accepted)==(int)batch->count;
    for(unsigned i=0;ok && i<batch->count;i++) {
        bool found=false;cJSON *item;
        cJSON_ArrayForEach(item,accepted)if(cJSON_IsString(item) && !strcmp(item->valuestring,batch->ids[i]))found=true;
        if(!found)ok=false;
    }
    cJSON_Delete(root);return ok;
}
static int exchange(const char *request,const char *url,const char *authorization,const char *body,reply_t *reply)
{
    memset(reply,0,sizeof(*reply));
    esp_http_client_config_t options={.url=url,.method=body?HTTP_METHOD_POST:HTTP_METHOD_GET,.timeout_ms=25000,.crt_bundle_attach=esp_crt_bundle_attach,.event_handler=receive,.user_data=reply,.disable_auto_redirect=true,.buffer_size=2048,.buffer_size_tx=1024};
    int64_t started=esp_timer_get_time();
    size_t request_bytes=body?strlen(body):0;
    esp_http_client_handle_t client=esp_http_client_init(&options);
    if(!client){log_http(request,reply,started,request_bytes,-1,ESP_FAIL);return -1;}
    esp_http_client_set_header(client,"Authorization",authorization);
    if(body){esp_http_client_set_header(client,"Content-Type","application/json");esp_http_client_set_post_field(client,body,request_bytes);}
    esp_err_t error=esp_http_client_perform(client);
    int status=esp_http_client_get_status_code(client);
    reply->transport_failed=error!=ESP_OK && !reply->overflow && (status<100 || (status>=200 && status<300));
    log_http(request,reply,started,request_bytes,status,error);
    esp_http_client_cleanup(client);
    return error==ESP_OK && !reply->overflow?status:-1;
}
typedef struct {char server[128];char id[25];char result[1025];uint8_t pending;} remote_result_t;
static bool send_result(nvs_handle_t cache,remote_result_t *saved,const char *authorization,reply_t *reply)
{
    cJSON *root=cJSON_CreateObject();if(!root)return false;cJSON_AddStringToObject(root,"result",saved->result);
    char *body=cJSON_PrintUnformatted(root);cJSON_Delete(root);if(!body)return false;
    char url[240];snprintf(url,sizeof(url),"%s/v1/device/commands/%s/result",saved->server,saved->id);
    int status=exchange("commands_result",url,authorization,body,reply);free(body);
    ESP_LOGI("upload","Command result acknowledgement HTTP=%d",status);
    if(status!=204 && status!=401 && status!=404 && status!=409)return false;
    saved->pending=0;
    return nvs_set_blob(cache,"last",saved,sizeof(*saved))==ESP_OK && nvs_commit(cache)==ESP_OK;
}
static void commands(const char *server,const char *authorization,reply_t *reply)
{
    nvs_handle_t cache;if(nvs_open("remote_cmd",NVS_READWRITE,&cache)!=ESP_OK)return;
    remote_result_t saved={0};size_t n=sizeof(saved);
    bool loaded=nvs_get_blob(cache,"last",&saved,&n)==ESP_OK;
    if(loaded && n==128+25+513){saved.pending=1;}
    else if(!loaded || n!=sizeof(saved)){memset(&saved,0,sizeof(saved));loaded=false;}
    saved.server[127]=0;saved.id[24]=0;saved.result[1024]=0;
    if(saved.pending && !send_result(cache,&saved,authorization,reply)){nvs_close(cache);return;}
    char url[240];snprintf(url,sizeof(url),"%s/v1/device/commands/next",server);
    if(exchange("commands_poll",url,authorization,NULL,reply)!=200){nvs_close(cache);return;}
    cJSON *root=cJSON_Parse(reply->data);
    cJSON *id=cJSON_GetObjectItemCaseSensitive(root,"id"),*text=cJSON_GetObjectItemCaseSensitive(root,"text");
    if(!cJSON_IsString(id) || !cJSON_IsString(text) || strlen(id->valuestring)!=24 || strspn(id->valuestring,"0123456789abcdef")!=24 || strlen(text->valuestring)>=TRACKER_COMMAND_SIZE){cJSON_Delete(root);nvs_close(cache);return;}
    char command_id[25],command[TRACKER_COMMAND_SIZE];strcpy(command_id,id->valuestring);strcpy(command,text->valuestring);cJSON_Delete(root);
    if(!loaded || strcmp(saved.id,command_id) || strcmp(saved.server,server)) {
        memset(&saved,0,sizeof(saved));snprintf(saved.server,sizeof(saved.server),"%s",server);strcpy(saved.id,command_id);saved.pending=1;
        strcpy(saved.result,"ERR EXECUTION_INTERRUPTED");
        if(nvs_set_blob(cache,"last",&saved,sizeof(saved))!=ESP_OK || nvs_commit(cache)!=ESP_OK){nvs_close(cache);return;}
        runtime_server(command,saved.result,sizeof(saved.result));
        memset(command,0,sizeof(command));
        if(nvs_set_blob(cache,"last",&saved,sizeof(saved))!=ESP_OK || nvs_commit(cache)!=ESP_OK){nvs_close(cache);return;}
    }
    send_result(cache,&saved,authorization,reply);nvs_close(cache);
}
static upload_result_t upload_attempt(const tracker_config_t *config,bool prefer_lte)
{
    int64_t started=esp_timer_get_time();
    upload_result_t report={.kind=UPLOAD_SKIPPED};
    if(!config->phones[0][0] || !config->apn[0] || strncmp(config->server,"https://",8) || time(NULL)<1735689600)return report;
    char token[128];
    if(!cloud_token(token,sizeof(token)))return report;
    upload_batch_t *batch=calloc(1,sizeof(*batch));reply_t *reply=calloc(1,sizeof(*reply));
    if(!batch || !reply){free(batch);free(reply);return report;}
    int64_t stage=esp_timer_get_time();
    bool has_batch=upload_queue_read(config->server,batch);
    log_stage("queue_read_initial",stage);
    stage=esp_timer_get_time();
    bool connected=cellular_connect(config,prefer_lte);
    log_stage("cellular_connect",stage);
    if(!connected) {
        atomic_store(&last_status,-1);report.kind=UPLOAD_CONNECT_FAILED;
        free(batch);free(reply);log_stage("uploader_attempt",started);return report;
    }
    report.kind=UPLOAD_SUCCESS;
    char url[160],authorization[136];
    size_t end=strlen(config->server);while(end && config->server[end-1]=='/')end--;
    snprintf(url,sizeof(url),"%.*s/v1/telemetry",(int)end,config->server);
    snprintf(authorization,sizeof(authorization),"Bearer %s",token);
    if(cloud_automatic() && !cloud_claimed()) {
        uint8_t mac[6];char id[13],registration_url[180],body[160];
        if(esp_read_mac(mac,ESP_MAC_WIFI_STA)!=ESP_OK){report.kind=UPLOAD_STORAGE_FAILED;goto disconnect;}
        for(unsigned i=0;i<6;i++)snprintf(id+i*2,3,"%02x",mac[i]);
        snprintf(registration_url,sizeof(registration_url),"%.*s/v1/device/register",(int)end,config->server);
        snprintf(body,sizeof(body),"{\"device_id\":\"%s\",\"claim_code\":\"%s\"}",id,cloud_claim_code());
        int status=exchange("register",registration_url,authorization,body,reply);
        memset(body,0,sizeof(body));atomic_store(&last_status,status);report.http_status=status;
        if(status!=200){report.kind=reply->transport_failed?UPLOAD_TRANSPORT_FAILED:UPLOAD_HTTP_FAILED;goto disconnect;}
        cJSON *root=cJSON_Parse(reply->data),*linked=cJSON_GetObjectItemCaseSensitive(root,"claimed"),*identity=cJSON_GetObjectItemCaseSensitive(root,"device_id");
        bool valid=cJSON_IsBool(linked) && cJSON_IsString(identity) && !strcmp(identity->valuestring,id);
        bool is_claimed=cJSON_IsTrue(linked);cJSON_Delete(root);
        if(!valid){report.kind=UPLOAD_HTTP_FAILED;goto disconnect;}
        if(!cloud_confirm(is_claimed)){report.kind=UPLOAD_STORAGE_FAILED;goto disconnect;}
        if(!is_claimed)goto disconnect;
    }
    int64_t deadline=esp_timer_get_time()+35000000;
    stage=esp_timer_get_time();
    memset(reply,0,sizeof(*reply));
    commands(config->server,authorization,reply);
    log_stage("commands",stage);
    if(reply->transport_failed){report.kind=UPLOAD_TRANSPORT_FAILED;goto disconnect;}
    stage=esp_timer_get_time();
    runtime_settings_report_poll();
    log_stage("settings",stage);
    stage=esp_timer_get_time();
    has_batch=upload_queue_read(config->server,batch);
    log_stage("queue_read",stage);
    for(unsigned attempt=0;has_batch && attempt<8;attempt++) {
        memset(reply,0,sizeof(*reply));
        size_t request_bytes=strlen(batch->body);
        esp_http_client_config_t options={.url=url,.method=HTTP_METHOD_POST,.timeout_ms=25000,.crt_bundle_attach=esp_crt_bundle_attach,.event_handler=receive,.user_data=reply,.disable_auto_redirect=true,.buffer_size=2048,.buffer_size_tx=1024};
        stage=esp_timer_get_time();
        esp_http_client_handle_t client=esp_http_client_init(&options);
        if(!client){report.kind=UPLOAD_STORAGE_FAILED;log_http("telemetry",reply,stage,request_bytes,-1,ESP_FAIL);break;}
        esp_http_client_set_header(client,"Content-Type","application/json");esp_http_client_set_header(client,"Authorization",authorization);
        esp_http_client_set_post_field(client,batch->body,request_bytes);
        esp_err_t result=esp_http_client_perform(client);int status=esp_http_client_get_status_code(client);
        log_http("telemetry",reply,stage,request_bytes,status,result);
        esp_http_client_cleanup(client);
        atomic_store(&last_status,result==ESP_OK?status:-2);
        report.http_status=result==ESP_OK?status:0;
        stage=esp_timer_get_time();
        bool accepted=result==ESP_OK && status==200 && !reply->overflow && acknowledged(batch,reply->data);
        log_stage("ack_validate",stage);
        if(!accepted) {report.kind=result!=ESP_OK && !reply->overflow && (status<100 || (status>=200 && status<300))?UPLOAD_TRANSPORT_FAILED:UPLOAD_HTTP_FAILED;ESP_LOGW("upload","Delivery not confirmed: transport=%d HTTP=%d",result,status);break;}
        stage=esp_timer_get_time();
        bool persisted=upload_queue_ack(batch);
        log_stage("ack_persist",stage);
        if(!persisted){report.kind=UPLOAD_STORAGE_FAILED;ESP_LOGW("upload","Cannot persist acknowledgement; will replay safely");break;}
        report.acknowledged+=batch->count;
        status_led_acknowledged();
        ESP_LOGI("upload","Server acknowledged %u events",batch->count);
        stage=esp_timer_get_time();
        if(stage>=deadline)break;
        has_batch=upload_queue_read(config->server,batch);
        log_stage("queue_read",stage);
        if(!has_batch)break;
    }
    if(report.kind!=UPLOAD_SUCCESS)goto disconnect;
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
    cellular_disconnect();
    log_stage("cellular_disconnect",stage);
    free(batch);free(reply);
    log_stage("uploader_attempt",started);
    return report;
}

upload_result_t uploader_run(const tracker_config_t *config)
{
    int64_t started=esp_timer_get_time();
    upload_result_t result=upload_attempt(config,true);
    if(result.kind==UPLOAD_CONNECT_FAILED || result.kind==UPLOAD_TRANSPORT_FAILED) {
        ESP_LOGW("upload","Data connection or HTTPS transport failed; retrying exchange once over GSM");
        unsigned acknowledged=result.acknowledged;
        result=upload_attempt(config,false);
        result.acknowledged+=acknowledged;
    }
    log_stage("uploader_total",started);
    return result;
}
