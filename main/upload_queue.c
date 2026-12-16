#include "upload_queue.h"
#include "storage.h"
#include "nvs.h"
#include "cJSON.h"
#include "psa/crypto.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <stdlib.h>
#include <inttypes.h>
#include <errno.h>

static char scope[128];
static uint64_t acknowledged;
static bool valid_event(const char *record,size_t size)
{
    cJSON *event=cJSON_ParseWithLength(record,size);
    if(!event)return false;
    const cJSON *device=cJSON_GetObjectItemCaseSensitive(event,"device"),*boot=cJSON_GetObjectItemCaseSensitive(event,"boot"),*seq=cJSON_GetObjectItemCaseSensitive(event,"seq");
    bool valid=cJSON_IsString(device)&&cJSON_IsString(boot)&&cJSON_IsNumber(seq);
    cJSON_Delete(event);return valid;
}
static bool append(upload_batch_t *batch,const char *record,size_t size)
{
    cJSON *event=cJSON_ParseWithLength(record,size);
    if(!event)return false;
    const cJSON *device=cJSON_GetObjectItemCaseSensitive(event,"device"),*boot=cJSON_GetObjectItemCaseSensitive(event,"boot"),*seq=cJSON_GetObjectItemCaseSensitive(event,"seq");
    if(!cJSON_IsString(device)||!cJSON_IsString(boot)||!cJSON_IsNumber(seq)){cJSON_Delete(event);return false;}
    size_t used=strlen(batch->body);
    while(size && (record[size-1]=='\n' || record[size-1]=='\r'))size--;
    if(batch->count>=UPLOAD_BATCH || used+size+4>=sizeof(batch->body)){cJSON_Delete(event);return false;}
    snprintf(batch->ids[batch->count],sizeof(batch->ids[0]),"%s:%s:%.0f",device->valuestring,boot->valuestring,seq->valuedouble);
    if(batch->count)batch->body[used++]=',';
    memcpy(batch->body+used,record,size);batch->body[used+size]=0;batch->count++;
    cJSON_Delete(event);return true;
}
// Outside Live Tracking a stop is sent as its first and last position of each batch: positions that continue the same
// stay (stay_fixes > 1, see stay_observe) between them stay in the journal but are not uploaded.
typedef enum {RECORD_OTHER,RECORD_POSITION,RECORD_STAY} record_kind_t;
static record_kind_t classify(const char *record,size_t size)
{
    cJSON *event=cJSON_ParseWithLength(record,size);
    if(!event)return RECORD_OTHER;
    const cJSON *type=cJSON_GetObjectItemCaseSensitive(event,"type"),*data=cJSON_GetObjectItemCaseSensitive(event,"data");
    record_kind_t kind=RECORD_OTHER;
    if(cJSON_IsString(type) && !strcmp(type->valuestring,"position")) {
        const cJSON *stay=cJSON_GetObjectItemCaseSensitive(data,"stay_fixes");
        bool live=cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(data,"live"));
        kind=!live && cJSON_IsNumber(stay) && stay->valuedouble>1?RECORD_STAY:RECORD_POSITION;
    }
    cJSON_Delete(event);return kind;
}
typedef struct {
    upload_batch_t *batch;
    char held[RING_PAYLOAD_SIZE+2];
    size_t held_size;
    bool holding,positioned;
} batch_reader_t;
static size_t trimmed(const char *record,size_t size)
{
    while(size && (record[size-1]=='\n' || record[size-1]=='\r'))size--;
    return size;
}
static bool room(const upload_batch_t *batch,unsigned records,size_t bytes)
{ return batch->count+records<=UPLOAD_BATCH && strlen(batch->body)+bytes+4*records+4<sizeof(batch->body); }
// Returns false when the record was not consumed and the batch is complete.
static bool consider(batch_reader_t *reader,const char *record,size_t size)
{
    upload_batch_t *batch=reader->batch;
    size=trimmed(record,size);
    if(size>RING_PAYLOAD_SIZE)return false;
    record_kind_t kind=classify(record,size);
    if(kind==RECORD_STAY && reader->positioned) {
        // A held point followed by another point of the same stay is a middle point: drop it.
        if(!room(batch,1,size))return false;
        memcpy(reader->held,record,size);reader->held_size=size;reader->holding=true;
        return true;
    }
    size_t reserved=reader->holding?reader->held_size:0;
    if(!room(batch,1+reader->holding,size+reserved))return false;
    if(kind!=RECORD_OTHER && reader->holding) {
        if(!append(batch,reader->held,reader->held_size))return false;
        reader->holding=false;
    }
    if(!append(batch,record,size))return false;
    if(kind!=RECORD_OTHER)reader->positioned=true;
    return true;
}
static bool finish(batch_reader_t *reader)
{
    if(reader->holding && !append(reader->batch,reader->held,reader->held_size))return false;
    reader->holding=false;return true;
}
typedef struct {
    upload_queue_stats_t *stats;
    unsigned limit;
    bool failed;
} stats_scan_t;
static bool stats_add(stats_scan_t *scan,const char *record,size_t size)
{
    if(!valid_event(record,size)){scan->failed=true;return false;}
    if(scan->stats->pending_records>=scan->limit){scan->stats->truncated=true;return false;}
    if(UINT64_MAX-scan->stats->pending_bytes<size){scan->failed=true;return false;}
    scan->stats->pending_records++;
    scan->stats->pending_bytes+=size;
    return true;
}
static bool stats_flash_visit(void *ctx,uint64_t position,const char *data,size_t size)
{
    (void)position;
    return stats_add(ctx,data,size);
}
static bool stored_cursor(const char *server,uint64_t *cursor)
{
    nvs_handle_t handle;
    if(nvs_open("upload",NVS_READONLY,&handle)!=ESP_OK)return false;
    char previous[128];size_t len=sizeof(previous);*cursor=0;
    if(nvs_get_str(handle,"server",previous,&len)==ESP_OK && !strcmp(previous,server))
        nvs_get_u64(handle,"cursor",cursor);
    nvs_close(handle);return true;
}
static bool stats_sd(const char *server,stats_scan_t *scan)
{
    DIR *dir=opendir("/sd");
    if(!dir)return errno==ENOENT;
    uint8_t hash[32];size_t written=0;char hash_hex[17];
    if(psa_crypto_init()!=PSA_SUCCESS || psa_hash_compute(PSA_ALG_SHA_256,(const uint8_t *)server,strlen(server),hash,sizeof(hash),&written)!=PSA_SUCCESS || written<8){closedir(dir);return false;}
    for(unsigned i=0;i<8;i++)snprintf(hash_hex+i*2,3,"%02x",hash[i]);
    struct dirent *entry;
    for(;;) {
        errno=0;entry=readdir(dir);
        if(!entry){if(errno){closedir(dir);return false;}break;}
        if(scan->stats->truncated)break;
        size_t len=strlen(entry->d_name);
        if(len!=44 || strncmp(entry->d_name,"track-",6) || strcmp(entry->d_name+38,".jsonl"))continue;
        char path[80],ack_path[112];
        snprintf(path,sizeof(path),"/sd/%.44s",entry->d_name);
        snprintf(ack_path,sizeof(ack_path),"%s.ack-%s",path,hash_hex);
        long offset=0;FILE *ack=fopen(ack_path,"r");
        if(ack) {
            if(fscanf(ack,"%ld",&offset)!=1 || offset<0)offset=0;
            if(ferror(ack)){fclose(ack);closedir(dir);return false;}
            if(fclose(ack)){closedir(dir);return false;}
        } else if(errno!=ENOENT){closedir(dir);return false;}
        FILE *file=fopen(path,"r");
        if(!file){closedir(dir);return false;}
        if(fseek(file,offset,SEEK_SET)){fclose(file);closedir(dir);return false;}
        char record[RING_PAYLOAD_SIZE+2];
        while(!scan->stats->truncated && fgets(record,sizeof(record),file)) {
            size_t size=strlen(record);
            if(!strchr(record,'\n')){scan->failed=true;break;}
            if(!stats_add(scan,record,size))break;
        }
        bool read_error=ferror(file)!=0;
        if(fclose(file))read_error=true;
        if(read_error || scan->failed){closedir(dir);return false;}
    }
    return closedir(dir)==0;
}
bool upload_queue_stats(const char *server,unsigned limit,upload_queue_stats_t *out)
{
    if(!server || !out || strlen(server)>=sizeof(scope))return false;
    memset(out,0,sizeof(*out));
    uint64_t cursor;
    if(!stored_cursor(server,&cursor))return false;
    stats_scan_t scan={.stats=out,.limit=limit};
    bool flash_ok=journal_flash_after(cursor,stats_flash_visit,&scan);
    if(scan.failed)return false;
    if(!flash_ok && !out->truncated && !strcmp(journal_backend(),"flash"))return false;
    if(!out->truncated && !stats_sd(server,&scan))return false;
    return !scan.failed;
}
static bool visit(void *ctx,uint64_t position,const char *data,size_t size)
{
    batch_reader_t *reader=ctx;
    if(!consider(reader,data,size))return false;
    reader->batch->position=position;return reader->batch->count<UPLOAD_BATCH;
}
bool upload_queue_read(const char *server,upload_batch_t *batch)
{
    if(strcmp(scope,server)) {
        nvs_handle_t handle;if(nvs_open("upload",NVS_READWRITE,&handle)!=ESP_OK)return false;
        char previous[128];size_t len=sizeof(previous);acknowledged=0;
        if(nvs_get_str(handle,"server",previous,&len)==ESP_OK && !strcmp(previous,server))nvs_get_u64(handle,"cursor",&acknowledged);
        else if(nvs_set_str(handle,"server",server)!=ESP_OK || nvs_set_u64(handle,"cursor",0)!=ESP_OK || nvs_commit(handle)!=ESP_OK){nvs_close(handle);return false;}
        nvs_close(handle);snprintf(scope,sizeof(scope),"%s",server);
    }
    memset(batch,0,sizeof(*batch));strcpy(batch->body,"{\"events\":[");
    batch_reader_t *reader=calloc(1,sizeof(*reader));
    if(!reader)return false;
    reader->batch=batch;
    journal_flash_after(acknowledged,visit,reader);
    if(!finish(reader)){free(reader);return false;}
    if(!batch->count) {
        DIR *dir=opendir("/sd");if(!dir){free(reader);return false;}
        uint8_t hash[32];size_t written=0;char hash_hex[17];
        if(psa_crypto_init()!=PSA_SUCCESS || psa_hash_compute(PSA_ALG_SHA_256,(const uint8_t *)server,strlen(server),hash,sizeof(hash),&written)!=PSA_SUCCESS){closedir(dir);free(reader);return false;}
        for(unsigned i=0;i<8;i++)snprintf(hash_hex+i*2,3,"%02x",hash[i]);
        struct dirent *entry;
        while((entry=readdir(dir))) {
            size_t len=strlen(entry->d_name);
            if(len!=44 || strncmp(entry->d_name,"track-",6) || strcmp(entry->d_name+38,".jsonl"))continue;
            char path[80];snprintf(path,sizeof(path),"/sd/%.44s",entry->d_name);
            snprintf(batch->ack_path,sizeof(batch->ack_path),"%s.ack-%s",path,hash_hex);
            FILE *ack=fopen(batch->ack_path,"r");long offset=0;if(ack){if(fscanf(ack,"%ld",&offset)!=1 || offset<0)offset=0;fclose(ack);}
            FILE *file=fopen(path,"r");if(!file)continue;
            if(fseek(file,offset,SEEK_SET)){fclose(file);continue;}
            char record[RING_PAYLOAD_SIZE+2];
            memset(reader,0,sizeof(*reader));reader->batch=batch;
            while(fgets(record,sizeof(record),file)) {
                if(!strchr(record,'\n') || !consider(reader,record,strlen(record)))break;
                batch->offset=ftell(file);
                if(batch->count==UPLOAD_BATCH)break;
            }
            fclose(file);
            if(!finish(reader)){closedir(dir);free(reader);return false;}
            if(batch->count){batch->sd=true;break;}
        }
        closedir(dir);
    }
    free(reader);
    if(!batch->count)return false;
    strcat(batch->body,"]}");return true;
}
bool upload_queue_ack(const upload_batch_t *batch)
{
    if(batch->sd) {
        char temporary[190];snprintf(temporary,sizeof(temporary),"%s.tmp",batch->ack_path);
        FILE *file=fopen(temporary,"w");if(!file)return false;
        bool ok=fprintf(file,"%ld\n",batch->offset)>0 && fflush(file)==0 && fsync(fileno(file))==0;
        if(fclose(file))ok=false;
        return ok && rename(temporary,batch->ack_path)==0;
    }
    nvs_handle_t handle;if(nvs_open("upload",NVS_READWRITE,&handle)!=ESP_OK)return false;
    bool ok=nvs_set_u64(handle,"cursor",batch->position)==ESP_OK && nvs_commit(handle)==ESP_OK;nvs_close(handle);
    if(ok)acknowledged=batch->position;
    return ok;
}
