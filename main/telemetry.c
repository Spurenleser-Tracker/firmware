#include "telemetry.h"
#include "telemetry.pb-c.h"
#include "cJSON.h"
#include "psa/crypto.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static const cJSON *field(const cJSON *object,const char *name)
{
    return cJSON_GetObjectItemCaseSensitive(object,name);
}

static char *text(const cJSON *object,const char *name)
{
    return cJSON_GetStringValue(field(object,name));
}

static bool scaled(const cJSON *data,const char *name,double factor,int32_t *out)
{
    double value=cJSON_GetNumberValue(field(data,name))*factor;
    if(!isfinite(value) || value<INT32_MIN || value>INT32_MAX || fabs(value-round(value))>0.000001)return false;
    *out=(int32_t)round(value);
    return true;
}

static bool count(const cJSON *data,const char *name,uint32_t *out)
{
    double value=cJSON_GetNumberValue(field(data,name));
    if(!isfinite(value) || value<0 || value>UINT32_MAX || value!=floor(value))return false;
    *out=(uint32_t)value;
    return true;
}

static bool read_sample(const cJSON *data,Spur__Sample *sample)
{
    char *power=text(data,"power_source"),*mode=text(data,"tracking_mode");
    if(!power || !mode)return false;
    if(!strcmp(power,"battery"))sample->power_source=SPUR__SAMPLE__POWER__BATTERY;
    else if(!strcmp(power,"external"))sample->power_source=SPUR__SAMPLE__POWER__EXTERNAL;
    else if(strcmp(power,"unknown"))return false;
    if(!strcmp(mode,"moving"))sample->tracking_mode=SPUR__SAMPLE__MODE__MOVING;
    else if(!strcmp(mode,"stationary"))sample->tracking_mode=SPUR__SAMPLE__MODE__STATIONARY;
    else if(!strcmp(mode,"energy_save"))sample->tracking_mode=SPUR__SAMPLE__MODE__ENERGY_SAVE;
    else if(strcmp(mode,"unknown"))return false;
    return scaled(data,"battery_mv",1,&sample->battery_mv) &&
        scaled(data,"battery_percent",1,&sample->battery_percent) &&
        count(data,"cycle_seconds",&sample->cycle_seconds) &&
        count(data,"send_seconds",&sample->send_seconds);
}

static bool position(const cJSON *data,Spur__Position *point)
{
    const cJSON *live=field(data,"live");
    point->has_live=live!=NULL;
    point->live=cJSON_IsTrue(live);
    return cJSON_GetArraySize(data)==13+point->has_live && (!live || cJSON_IsBool(live)) &&
        read_sample(data,point->sample) && cJSON_IsTrue(field(data,"valid")) &&
        scaled(data,"latitude",1000000,&point->latitude_e6) &&
        scaled(data,"longitude",1000000,&point->longitude_e6) &&
        scaled(data,"speed_kmh",1000,&point->speed_milli_kmh) &&
        scaled(data,"hdop",10,&point->hdop_tenths) &&
        scaled(data,"course",1,&point->course) &&
        count(data,"stay_fixes",&point->stay_fixes);
}

static bool modem_millis(const char *utc,int64_t *millis)
{
    if(strlen(utc)!=18 || strspn(utc,"0123456789")!=14 || utc[14]!='.' || strspn(utc+15,"0123456789")!=3)return false;
    struct tm tm={0};
    int ms;
    if(sscanf(utc,"%4d%2d%2d%2d%2d%2d.%3d",&tm.tm_year,&tm.tm_mon,&tm.tm_mday,&tm.tm_hour,&tm.tm_min,&tm.tm_sec,&ms)!=7)return false;
    tm.tm_year-=1900;
    tm.tm_mon--;
    // app_main sets TZ to UTC. Preserve the journal spelling for replay hashes.
    time_t seconds=mktime(&tm);
    char check[16];
    if(seconds<0 || strftime(check,sizeof(check),"%Y%m%d%H%M%S",&tm)!=14 || strncmp(check,utc,14))return false;
    *millis=(int64_t)seconds*1000+ms;
    return true;
}

typedef struct {
    char device[13],boot[33];
    bool has_time;
    int64_t base_ms;
    size_t written;
} encoder_t;

static bool encode_record(encoder_t *state,const cJSON *row,uint8_t *buffer,size_t available)
{
    Spur__Batch batch=SPUR__BATCH__INIT;
    Spur__Event event=SPUR__EVENT__INIT;
    Spur__Position point=SPUR__POSITION__INIT;
    Spur__Sample sample=SPUR__SAMPLE__INIT;
    Spur__Battery battery=SPUR__BATTERY__INIT;
    point.sample=&sample;
    Spur__JournalData other=SPUR__JOURNAL_DATA__INIT;
    char *device=text(row,"device"),*boot=text(row,"boot"),*utc=text(row,"utc");
    double seq=cJSON_GetNumberValue(field(row,"seq")),uptime=cJSON_GetNumberValue(field(row,"uptime_ms"));
    const cJSON *data=field(row,"data");
    other.source=text(row,"source");
    other.type=text(row,"type");
    if(!device || strlen(device)!=12 || !boot || strlen(boot)!=32 || !other.source || !other.type ||
       !cJSON_IsObject(data) || cJSON_GetNumberValue(field(row,"v"))!=1 ||
       !(seq>=0 && seq<0x1p53 && seq==floor(seq)) || !(uptime>=0 && uptime<0x1p53 && uptime==floor(uptime)) ||
       (!utc && !cJSON_IsNull(field(row,"utc"))))return false;
    event.seq=(uint64_t)seq;
    event.uptime_ms=(uint64_t)uptime;
    if(!state->written) {
        batch.device=strcpy(state->device,device);
        batch.boot=strcpy(state->boot,boot);
    } else if(strcmp(state->device,device))return false;
    if(strcmp(state->boot,boot))event.boot_override=boot;
    int64_t millis;
    if(utc && modem_millis(utc,&millis)) {
        if(!state->has_time) {
            state->has_time=true;
            batch.has_base_ms=true;
            state->base_ms=batch.base_ms=millis;
        }
        event.timestamp_case=SPUR__EVENT__TIMESTAMP_OFFSET_MS;
        event.offset_ms=millis-state->base_ms;
    } else if(utc) {
        event.timestamp_case=SPUR__EVENT__TIMESTAMP_UTC;
        event.utc=utc;
    }
    if(!strcmp(other.source,"gnss") && !strcmp(other.type,"position") && position(data,&point)) {
        event.payload_case=SPUR__EVENT__PAYLOAD_POSITION;
        event.position=&point;
    } else if(!strcmp(other.source,"device") && !strcmp(other.type,"battery") &&
              cJSON_GetArraySize(data)==7 && cJSON_IsBool(field(data,"fix")) && read_sample(data,&sample)) {
        battery.sample=&sample;
        battery.fix=cJSON_IsTrue(field(data,"fix"));
        event.payload_case=SPUR__EVENT__PAYLOAD_BATTERY;
        event.battery=&battery;
    } else {
        other.data_json.data=(uint8_t *)cJSON_PrintUnformatted(data);
        if(!other.data_json.data)return false;
        other.data_json.len=strlen((char *)other.data_json.data);
        event.payload_case=SPUR__EVENT__PAYLOAD_OTHER;
        event.other=&other;
    }
    // Concatenated protobuf messages merge repeated events. Never overwrite unread rows.
    Spur__Event *item=&event;
    batch.n_events=1;
    batch.events=&item;
    bool fits=spur__batch__get_packed_size(&batch)<=available-state->written;
    if(fits)state->written+=spur__batch__pack(&batch,buffer+state->written);
    cJSON_free(other.data_json.data);
    return fits;
}

bool telemetry_encode(upload_batch_t *batch,uint8_t digest[TELEMETRY_ACK_SIZE])
{
    encoder_t state={0};
    size_t cursor=0;
    if(!batch->count || batch->count>UPLOAD_BATCH || batch->used>sizeof(batch->body))return false;
    for(unsigned i=0;i<batch->count;i++) {
        char *record=batch->body+cursor;
        char *end=memchr(record,0,batch->used-cursor);
        if(!end)return false;
        cursor=(size_t)(end-batch->body)+1;
        cJSON *row=cJSON_Parse(record);
        bool ok=row && encode_record(&state,row,(uint8_t *)batch->body,cursor);
        cJSON_Delete(row);
        if(!ok)return false;
    }
    if(cursor!=batch->used)return false;
    batch->used=state.written;
    size_t length=0;
    return psa_crypto_init()==PSA_SUCCESS &&
        psa_hash_compute(PSA_ALG_SHA_256,(uint8_t *)batch->body,batch->used,digest,TELEMETRY_ACK_SIZE,&length)==PSA_SUCCESS &&
        length==TELEMETRY_ACK_SIZE;
}
