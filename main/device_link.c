#include "device_link.h"
#include "energy_policy.h"
#include "device_tls.h"
#include "telemetry.pb-c.h"
#include "esp_log.h"
#include "esp_timer.h"
#include <stdlib.h>
#include <string.h>

static int validate(const Spur__Reply *reply,const uint8_t *digest,device_command_t *poll)
{
    if(!reply)return LINK_INVALID;
    if(reply->status>=400 && reply->status<=599)return (int)reply->status;
    if(reply->status!=(digest || reply->command || reply->energy?200u:204u))return LINK_INVALID;
    if(digest) {
        if(!reply->has_digest || reply->digest.len!=TELEMETRY_ACK_SIZE ||
           memcmp(reply->digest.data,digest,TELEMETRY_ACK_SIZE))return LINK_INVALID;
    } else if(reply->has_digest)return LINK_INVALID;
    if(reply->command) {
        const char *id=reply->command->id,*text=reply->command->text;
        if(!poll || strlen(id)!=24 || strspn(id,"0123456789abcdef")!=24 ||
           !*text || strlen(text)>=sizeof(poll->text))return LINK_INVALID;
        strcpy(poll->id,id);
        strcpy(poll->text,text);
    }
    if(reply->energy) {
        const Spur__EnergyPlan *plan=reply->energy;
        if(!poll || plan->has_home_latitude_e6!=plan->has_home_longitude_e6 ||
           plan->home_latitude_e6 < -90000000 || plan->home_latitude_e6 > 90000000 ||
           plan->home_longitude_e6 < -180000000 || plan->home_longitude_e6 > 180000000 ||
           plan->live_seconds>900)return LINK_INVALID;
        energy_sync(&(energy_plan_t){.guard=plan->guard,.home=plan->has_home_latitude_e6,
            .latitude_e6=plan->home_latitude_e6,.longitude_e6=plan->home_longitude_e6,.live_seconds=plan->live_seconds});
    } else if(poll)energy_sync(NULL);
    return (int)reply->status;
}

static int exchange(const char *server,Spur__Request *request,const uint8_t *digest,device_command_t *poll)
{
    int64_t start=esp_timer_get_time();
    request->version=1;
    if(poll) {
        memset(poll,0,sizeof(*poll));
        request->has_poll=true;
        request->poll=true;
        request->energy_mode=(char *)energy_mode();
    }
    size_t size=spur__request__get_packed_size(request);
    if(size>UPLOAD_BODY_SIZE+256)return LINK_INVALID;
    uint8_t *frame=malloc(size+2);
    if(!frame)return LINK_MEMORY;
    frame[0]=(uint8_t)(size>>8);
    frame[1]=(uint8_t)size;
    spur__request__pack(request,frame+2);
    uint8_t bytes[512];
    int length=device_tls_transfer(server,frame,size+2,bytes,sizeof(bytes));
    memset(frame,0,size+2);
    free(frame);
    if(length<0)return LINK_IO;
    Spur__Reply *reply=spur__reply__unpack(NULL,length,bytes);
    int status=validate(reply,digest,poll);
    if(reply)spur__reply__free_unpacked(reply,NULL);
    if(status<0 || status>=400)device_tls_close();
    ESP_LOGI("device_link","status=%d tx=%u rx=%d ms=%lld",status,(unsigned)size+2,length+2,
        (long long)((esp_timer_get_time()-start)/1000));
    return status;
}

int device_sync(const char *server,const char *token,const upload_batch_t *batch,
                const uint8_t *digest,device_command_t *poll)
{
    Spur__Request request=SPUR__REQUEST__INIT;
    request.token=(char *)token;
    if(batch) {
        request.body_case=SPUR__REQUEST__BODY_BATCH;
        request.batch.data=(uint8_t *)batch->body;
        request.batch.len=batch->used;
    }
    return exchange(server,&request,digest,poll);
}

int device_result(const char *server,const char *token,const char *id,const char *result)
{
    Spur__Request request=SPUR__REQUEST__INIT;
    Spur__Command command=SPUR__COMMAND__INIT;
    command.id=(char *)id;
    command.text=(char *)result;
    request.token=(char *)token;
    request.body_case=SPUR__REQUEST__BODY_RESULT;
    request.result=&command;
    return exchange(server,&request,NULL,NULL);
}
