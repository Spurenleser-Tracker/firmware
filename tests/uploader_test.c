#include "status_led.h"
static unsigned led_acknowledgements;
void status_led_acknowledged(void) {led_acknowledgements++;}
#include "cellular.h"
#include "cloud.h"
#include "esp_mac.h"
#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_timer.h"
#include "nvs.h"
#include "ota.h"
#include "runtime.h"
#include "telemetry.h"
#include "device_tls.h"
#include "energy_policy.h"
#include "telemetry.pb-c.h"
#include <openssl/sha.h>
#include "uploader.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static Spur__EnergyPlan *energy;
static bool automatic_cloud,claimed_cloud,confirmed_cloud;
bool cloud_token(char *out,unsigned capacity) {assert(capacity>=128);strcpy(out,"token");return true;}
bool cloud_automatic(void) {return automatic_cloud;}
bool cloud_claimed(void) {return claimed_cloud;}
const char *cloud_claim_code(void) {return "claim_0123456789abcdef0123456789abcdef";}
bool cloud_confirm(bool claimed) {confirmed_cloud=true;claimed_cloud=claimed;return true;}
esp_err_t esp_read_mac(uint8_t *mac,int type) {(void)type;memset(mac,0x12,6);return ESP_OK;}
#define COUNT(array) (sizeof(array)/sizeof((array)[0]))
#define SERVER "https://tracker.example"
#define POLL "/v1/device/commands/next"
#define COMMAND_ID "0123456789abcdef01234567"
#define COMMAND_RESULT "/v1/device/commands/" COMMAND_ID "/result"
#define COMMAND_JSON "{\"id\":\"" COMMAND_ID "\",\"text\":\"VERSION\"}"
#define RESULT_JSON "{\"result\":\"OK\"}"
#define TELEMETRY "/v1/telemetry"
#define BODY(seq) "{\"v\":1,\"device\":\"000000000001\",\"boot\":\"00000000000000000000000000000002\",\"seq\":" seq ",\"uptime_ms\":0,\"utc\":null,\"source\":\"device\",\"type\":\"boot\",\"data\":{}}"
#define BODY_1 BODY("1")
#define BODY_2 BODY("2")
static char ACK_1[32],ACK_2[32];

typedef struct {
    unsigned connection;
    const char *path,*body;
    esp_err_t result;
    int status;
    const char *response;
} request_t;

static struct fake_http_client {
    const request_t *request;
    esp_err_t (*receive)(esp_http_client_event_t *);
    void *user_data;
    bool initialized,body_set;
} http;

static const tracker_config_t config={.apn="internet",.server=SERVER,.phones={"+48123456789"}};
static const request_t *requests;
static size_t request_count,request_index;
static bool connect_ok[2],connected,ota_ok[2],persist_ok;
static unsigned connections,disconnects,ota_checks,queued,removed,ack_attempts,command_executions;
static unsigned char saved_command[2048];
static size_t saved_command_size;

static void reset(const request_t *script,size_t count,unsigned events)
{
    assert(!connected && !http.initialized);
    automatic_cloud=claimed_cloud=confirmed_cloud=false;
    requests=script;
    request_count=count;
    request_index=0;
    connect_ok[0]=connect_ok[1]=true;
    ota_ok[0]=ota_ok[1]=true;
    persist_ok=true;
    connections=disconnects=ota_checks=removed=ack_attempts=0;
    queued=events;led_acknowledgements=0;
    command_executions=0;
    saved_command_size=0;
}

static void check(upload_result_t report,upload_result_kind_t kind,int status,unsigned acknowledged,
                  unsigned expected_connections,unsigned expected_disconnects,unsigned expected_ota)
{
    assert(report.kind==kind && report.http_status==status && report.acknowledged==acknowledged);
    assert(request_index==request_count);
    assert(connections==expected_connections && disconnects==expected_disconnects);
    assert(ota_checks==expected_ota && removed==acknowledged);
    assert(led_acknowledgements==acknowledged);
    assert(!connected && !http.initialized);
}

bool cellular_connect(const tracker_config_t *settings,bool prefer_lte)
{
    assert(settings==&config && !connected && connections<COUNT(connect_ok));
    assert(prefer_lte==(connections==0));
    connected=connect_ok[connections++];
    return connected;
}

void cellular_disconnect(void)
{
    assert(connected && !http.initialized);
    connected=false;
    disconnects++;
}

bool upload_queue_read(const char *server,upload_batch_t *batch)
{
    assert(!strcmp(server,SERVER));
    if(removed==queued)return false;
    assert(removed<2);
    batch->count=1;
    batch->position=removed;
    strcpy(batch->body,removed==0?BODY_1:BODY_2);
    batch->used=strlen(batch->body)+1;
    return true;
}

bool upload_queue_ack(const upload_batch_t *batch)
{
    assert(connected && removed<queued && batch->position==removed && batch->count==1);
    ack_attempts++;
    if(persist_ok)removed++;
    return persist_ok;
}

void device_tls_close(void) {}

int device_tls_transfer(const char *server,const uint8_t *frame,size_t size,uint8_t *response,size_t capacity)
{
    assert(connected && !http.initialized && !strcmp(server,SERVER));
    assert(size>=2 && size==2u+256u*frame[0]+frame[1]);
    Spur__Request *message=spur__request__unpack(NULL,size-2,frame+2);
    assert(message && message->version==1 && !strcmp(message->token,"token"));
    assert(request_index<request_count);
    const request_t *request=&requests[request_index++];
    assert(request->connection==connections);
    Spur__Reply reply=SPUR__REPLY__INIT;
    Spur__Command command=SPUR__COMMAND__INIT;
    reply.status=request->status;
    if(message->poll) {
        assert(message->energy_mode && !strcmp(message->energy_mode,energy_mode()));
        reply.energy=energy;
    } else assert(!message->energy_mode);
    if(!strcmp(request->path,TELEMETRY)) {
        assert(message->body_case==SPUR__REQUEST__BODY_BATCH);
        Spur__Batch *decoded=spur__batch__unpack(NULL,message->batch.len,message->batch.data);
        unsigned seq=!strcmp(request->body,BODY_1)?1:2;
        assert(decoded && decoded->n_events==1 && decoded->events[0]->seq==seq);
        assert(message->poll==(seq==1 || connections==2));
        SHA256(message->batch.data,message->batch.len,(unsigned char *)(seq==1?ACK_1:ACK_2));
        spur__batch__free_unpacked(decoded,NULL);
        if(request->response==ACK_1 || request->response==ACK_2) {
            reply.has_digest=true;
            reply.digest.len=32;
            reply.digest.data=(uint8_t *)request->response;
        }
    } else if(!strcmp(request->path,POLL)) {
        assert(message->poll && message->body_case==SPUR__REQUEST__BODY__NOT_SET);
        if(request->response) {
            command.id=COMMAND_ID;
            command.text="VERSION";
            reply.command=&command;
        }
    } else {
        assert(!strcmp(request->path,COMMAND_RESULT) && !message->poll);
        assert(message->body_case==SPUR__REQUEST__BODY_RESULT);
        assert(!strcmp(message->result->id,COMMAND_ID) && !strcmp(message->result->text,"OK"));
    }
    spur__request__free_unpacked(message,NULL);
    if(request->result!=ESP_OK)return -1;
    assert(spur__reply__get_packed_size(&reply)<=capacity);
    return spur__reply__pack(&reply,response);
}

esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t *options)
{
    assert(connected && !http.initialized);
    assert(!request_index || requests[request_index-1].connection!=connections);
    http=(struct fake_http_client){.receive=options->event_handler,.user_data=options->user_data,.initialized=true};
    assert(request_index<request_count && options->method==HTTP_METHOD_POST);
    http.request=&requests[request_index++];
    assert(!strcmp(options->url,SERVER "/v1/device/register"));
    return &http;
}

esp_err_t esp_http_client_set_header(esp_http_client_handle_t client,const char *name,const char *value)
{
    assert(client==&http && client->initialized);
    if(!strcmp(name,"Authorization"))assert(!strcmp(value,"Bearer token"));
    else assert(!strcmp(name,"Content-Type") && !strcmp(value,"application/json"));
    return ESP_OK;
}

esp_err_t esp_http_client_set_post_field(esp_http_client_handle_t client,const char *body,int length)
{
    assert(client==&http && client->initialized && client->request->body);
    assert((size_t)length==strlen(client->request->body) && !strcmp(body,client->request->body));
    client->body_set=true;
    return ESP_OK;
}

esp_err_t esp_http_client_perform(esp_http_client_handle_t client)
{
    assert(client==&http && client->initialized && client->body_set==(client->request->body!=NULL));
    const request_t *request=client->request;
    if(request->response) {
        esp_http_client_event_t event={.event_id=HTTP_EVENT_ON_DATA,.user_data=client->user_data,
            .data=(void *)request->response,.data_len=strlen(request->response)};
        esp_err_t delivered=client->receive(&event);
        if(delivered!=ESP_OK)return delivered;
    }
    return request->result;
}

int esp_http_client_get_status_code(esp_http_client_handle_t client)
{
    assert(client==&http && client->initialized);
    return client->request->status;
}

esp_err_t esp_http_client_cleanup(esp_http_client_handle_t client)
{
    assert(client==&http && client->initialized);
    client->initialized=false;
    return ESP_OK;
}

esp_err_t esp_crt_bundle_attach(void *settings)
{
    (void)settings;
    return ESP_OK;
}

esp_err_t nvs_open(const char *name,int mode,nvs_handle_t *handle)
{
    if(!strcmp(name,"cloud")) {
        assert(mode==NVS_READONLY);
        *handle=1;
    } else {
        assert(!strcmp(name,"remote_cmd") && mode==NVS_READWRITE);
        *handle=2;
    }
    return ESP_OK;
}

esp_err_t nvs_get_str(nvs_handle_t handle,const char *name,char *out,size_t *size)
{
    assert(handle==1 && !strcmp(name,"device_token") && *size>=sizeof("token"));
    strcpy(out,"token");
    *size=sizeof("token");
    return ESP_OK;
}

esp_err_t nvs_get_blob(nvs_handle_t handle,const char *name,void *out,size_t *size)
{
    assert(handle==2 && !strcmp(name,"last") && *size>=saved_command_size);
    if(!saved_command_size)return ESP_ERR_NVS_NOT_FOUND;
    *size=saved_command_size;
    memcpy(out,saved_command,*size);
    return ESP_OK;
}

esp_err_t nvs_set_blob(nvs_handle_t handle,const char *name,const void *data,size_t size)
{
    assert(handle==2 && !strcmp(name,"last") && size<=sizeof(saved_command));
    memcpy(saved_command,data,size);
    saved_command_size=size;
    return ESP_OK;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    assert(handle==2);
    return ESP_OK;
}

void nvs_close(nvs_handle_t handle)
{
    assert(handle==1 || handle==2);
}

bool runtime_settings_report_poll(void)
{
    assert(connected);
    return true;
}

void runtime_server(const char *command,char *reply,unsigned capacity)
{
    assert(connected && connections==1 && !strcmp(command,"VERSION") && capacity>=sizeof("OK"));
    command_executions++;
    strcpy(reply,"OK");
}

void runtime_power(bool *external_power,int *battery_percent)
{
    *external_power=true;
    *battery_percent=80;
}

bool ota_check(const tracker_config_t *settings,const char *authorization,bool external_power,int battery_percent)
{
    assert(connected && settings==&config && !strcmp(authorization,"Bearer token"));
    assert(external_power && battery_percent==80);
    ota_checks++;
    return ota_ok[connections-1];
}

int64_t esp_timer_get_time(void)
{
    return 1000000;
}

time_t test_clock(time_t *out)
{
    const time_t fixed=1760000000;
    if(out)*out=fixed;
    return fixed;
}

void test_log(const char *tag,const char *format,...)
{
    (void)tag;
    (void)format;
}

static void energy_poll(void)
{
    const request_t poll[]={{1,POLL,NULL,ESP_OK,200,NULL}};
    const request_t legacy[]={{1,POLL,NULL,ESP_OK,204,NULL}};
    const request_t batched[]={{1,TELEMETRY,BODY_1,ESP_OK,200,ACK_1},{1,TELEMETRY,BODY_2,ESP_OK,200,ACK_2}};
    Spur__EnergyPlan plan=SPUR__ENERGY_PLAN__INIT;
    plan.guard=true;
    plan.has_live_seconds=true;
    plan.live_seconds=600;
    energy=&plan;
    reset(poll,1,0);
    check(uploader_run(&config),UPLOAD_SUCCESS,0,0,1,1,1);
    assert(energy_enabled());
    energy_timing((power_timing_t)POWER_TIMING_DEFAULTS,POWER_SOURCE_EXTERNAL,-1,false);
    assert(!strcmp(energy_mode(),"live"));
    plan.live_seconds=0;
    reset(batched,2,2);
    check(uploader_run(&config),UPLOAD_SUCCESS,200,2,1,1,1);
    energy_timing((power_timing_t)POWER_TIMING_DEFAULTS,POWER_SOURCE_EXTERNAL,-1,false);
    assert(!strcmp(energy_mode(),"guard"));
    plan.live_seconds=901;
    reset(poll,1,0);
    assert(uploader_run(&config).kind!=UPLOAD_SUCCESS);
    assert(energy_enabled());
    energy=NULL;
    reset(legacy,1,0);
    check(uploader_run(&config),UPLOAD_SUCCESS,0,0,1,1,1);
    assert(!energy_enabled());
}

static void connect_fallback(void)
{
    const request_t script[]={
        {2,TELEMETRY,BODY_1,ESP_OK,200,ACK_1},
    };
    reset(script,COUNT(script),1);
    connect_ok[0]=false;
    check(uploader_run(&config),UPLOAD_SUCCESS,200,1,2,1,1);
}

static void commands_fallback(void)
{
    const request_t script[]={
        {1,POLL,NULL,ESP_FAIL,0,NULL},
        {2,POLL,NULL,ESP_OK,204,NULL},
    };
    reset(script,COUNT(script),0);
    check(uploader_run(&config),UPLOAD_SUCCESS,0,0,2,2,1);
}

static void command_result_retries_without_reexecuting(void)
{
    const request_t script[]={
        {1,POLL,NULL,ESP_OK,200,COMMAND_JSON},
        {1,COMMAND_RESULT,RESULT_JSON,ESP_FAIL,0,NULL},
        {2,COMMAND_RESULT,RESULT_JSON,ESP_OK,204,NULL},
        {2,POLL,NULL,ESP_OK,204,NULL},
    };
    reset(script,COUNT(script),0);
    check(uploader_run(&config),UPLOAD_SUCCESS,0,0,2,2,1);
    assert(command_executions==1);
}

static void telemetry_fallback(void)
{
    const request_t script[]={
        {1,TELEMETRY,BODY_1,ESP_FAIL,0,NULL},
        {2,TELEMETRY,BODY_1,ESP_OK,200,ACK_1},
    };
    reset(script,COUNT(script),1);
    check(uploader_run(&config),UPLOAD_SUCCESS,200,1,2,2,1);
    assert(ack_attempts==1);
}

static void telemetry_rejected(esp_err_t result,int status,const char *response,bool persist,
                               upload_result_kind_t kind,int report_status)
{
    const request_t script[]={
        {1,TELEMETRY,BODY_1,result,status,response},
    };
    reset(script,COUNT(script),1);
    persist_ok=persist;
    check(uploader_run(&config),kind,report_status,0,1,1,0);
    assert(ack_attempts==(persist?0:1));
}

static void ota_failure_preserves_acknowledgements(void)
{
    const request_t script[]={
        {1,TELEMETRY,BODY_1,ESP_OK,200,ACK_1},
        {1,TELEMETRY,BODY_2,ESP_OK,200,ACK_2},
    };
    reset(script,COUNT(script),2);
    ota_ok[0]=false;
    check(uploader_run(&config),UPLOAD_SUCCESS,200,2,1,1,1);
    assert(ack_attempts==2);
}

static void both_attempts_fail(void)
{
    const request_t script[]={
        {1,TELEMETRY,BODY_1,ESP_OK,200,ACK_1},
        {1,TELEMETRY,BODY_2,ESP_FAIL,0,NULL},
        {2,TELEMETRY,BODY_2,ESP_FAIL,0,NULL},
    };
    reset(script,COUNT(script),2);
    check(uploader_run(&config),UPLOAD_TRANSPORT_FAILED,0,1,2,2,0);
    assert(ack_attempts==1);
}

int main(void)
{
    const request_t registration[]={{1,"/v1/device/register","{\"device_id\":\"121212121212\",\"claim_code\":\"claim_0123456789abcdef0123456789abcdef\"}",ESP_OK,200,"{\"device_id\":\"121212121212\",\"claimed\":false}"}};
    reset(registration,COUNT(registration),1);automatic_cloud=true;
    check(uploader_run(&config),UPLOAD_SUCCESS,200,0,1,1,0);assert(confirmed_cloud && !claimed_cloud && !removed);
    const request_t conflict[]={{1,"/v1/device/register",registration[0].body,ESP_OK,409,"{}"}};
    reset(conflict,COUNT(conflict),1);automatic_cloud=true;
    check(uploader_run(&config),UPLOAD_HTTP_FAILED,409,0,1,1,0);assert(!confirmed_cloud);
    const request_t malformed[]={{1,"/v1/device/register",registration[0].body,ESP_OK,200,"{\"claimed\":true}"}};
    reset(malformed,COUNT(malformed),1);automatic_cloud=true;
    check(uploader_run(&config),UPLOAD_HTTP_FAILED,200,0,1,1,0);assert(!confirmed_cloud);
    const request_t linked[]={
        {1,"/v1/device/register",registration[0].body,ESP_OK,200,"{\"device_id\":\"121212121212\",\"claimed\":true}"},
        {1,TELEMETRY,BODY_1,ESP_OK,200,ACK_1}
    };
    reset(linked,COUNT(linked),1);automatic_cloud=true;
    check(uploader_run(&config),UPLOAD_SUCCESS,200,1,1,1,1);assert(confirmed_cloud && claimed_cloud);
    energy_poll();
    connect_fallback();
    commands_fallback();
    command_result_retries_without_reexecuting();
    telemetry_fallback();
    telemetry_rejected(ESP_OK,401,NULL,true,UPLOAD_HTTP_FAILED,401);
    telemetry_rejected(ESP_OK,500,NULL,true,UPLOAD_HTTP_FAILED,500);
    telemetry_rejected(ESP_OK,200,NULL,true,UPLOAD_HTTP_FAILED,0);
    telemetry_rejected(ESP_OK,200,ACK_2,true,UPLOAD_HTTP_FAILED,0);
    telemetry_rejected(ESP_OK,200,ACK_1,false,UPLOAD_STORAGE_FAILED,200);

    ota_failure_preserves_acknowledgements();
    both_attempts_fail();
    puts("uploader tests passed");
}
