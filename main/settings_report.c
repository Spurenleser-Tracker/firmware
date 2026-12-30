#include "settings_report.h"
#include "storage.h"
#include "nvs.h"
#include "psa/crypto.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REPORT_STATE_VERSION 3
#define REPORT_QUEUE_CAPACITY 2
#define REPORT_CHUNK_BYTES 48
#define REPORT_CHUNK_COUNT ((SETTINGS_REPORT_MAX_BYTES+REPORT_CHUNK_BYTES-1)/REPORT_CHUNK_BYTES)

typedef struct {
    uint32_t revision;
    uint16_t length;
    uint16_t next_part;
    uint8_t total_parts;
    uint8_t expedite;
    char snapshot[SETTINGS_REPORT_MAX_BYTES+1];
} report_item_t;

typedef struct {
    uint32_t version;
    tracker_config_t config;
    uint32_t reported_revision;
    uint8_t reported_valid;
    uint8_t count;
    report_item_t items[REPORT_QUEUE_CAPACITY];
} report_state_t;

// Version 1 stored settings layout 3. Migrate in memory until the next store.
typedef struct {
    uint32_t version;
    tracker_config_v3_t config;
    uint32_t reported_revision;
    uint8_t reported_valid;
    uint8_t count;
    report_item_t items[REPORT_QUEUE_CAPACITY];
} report_state_v1_t;

static esp_err_t state_load_v1(nvs_handle_t handle,report_state_t *state)
{
    report_state_v1_t *old=calloc(1,sizeof(*old));
    if(!old)return ESP_ERR_NO_MEM;
    size_t size=sizeof(*old);
    esp_err_t error=nvs_get_blob(handle,"state",old,&size);
    if(error==ESP_OK && (size!=sizeof(*old) || old->version!=1 || old->config.version!=3))error=ESP_ERR_INVALID_STATE;
    if(error==ESP_OK) {
        state->version=REPORT_STATE_VERSION;
        tracker_config_upgrade(&old->config,&state->config);
        state->reported_revision=old->reported_revision;state->reported_valid=old->reported_valid;state->count=old->count;
        memcpy(state->items,old->items,sizeof(state->items));
    }
    free(old);return error;
}

static report_state_t *state_alloc(void)
{ return calloc(1,sizeof(report_state_t)); }

static esp_err_t state_load(nvs_handle_t handle,report_state_t *state)
{
    size_t size=0;
    esp_err_t error=nvs_get_blob(handle,"state",NULL,&size);
    if(error!=ESP_OK)return error;
    if(size==sizeof(report_state_v1_t)) {error=state_load_v1(handle,state);size=sizeof(*state);}
    else {
        const size_t old_tail=offsetof(report_state_t,config)+TRACKER_CONFIG_V4_SIZE;
        const size_t tail=offsetof(report_state_t,reported_revision);
        const size_t tail_size=sizeof(*state)-tail;
        if(size!=sizeof(*state) && size!=old_tail+tail_size)return ESP_ERR_INVALID_STATE;
        error=nvs_get_blob(handle,"state",state,&size);
        if(error==ESP_OK && size==old_tail+tail_size) {
            if(state->version!=2 || state->config.version!=4)return ESP_ERR_INVALID_STATE;
            // Keep the entire report queue, including partial uploads, after expanding config.
            memmove((uint8_t *)state+tail,(uint8_t *)state+old_tail,tail_size);
            tracker_config_upgrade_v4(&state->config);
            state->version=REPORT_STATE_VERSION;
            size=sizeof(*state);
        }
    }
    if(error!=ESP_OK)return error;
    if(size!=sizeof(*state) || state->version!=REPORT_STATE_VERSION || state->count>REPORT_QUEUE_CAPACITY)return ESP_ERR_INVALID_STATE;
    for(unsigned i=0;i<state->count;i++) {
        report_item_t *item=&state->items[i];
        if(!item->length || item->length>SETTINGS_REPORT_MAX_BYTES || !item->total_parts || item->total_parts>REPORT_CHUNK_COUNT || item->next_part>item->total_parts || item->snapshot[item->length])return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static bool state_store(nvs_handle_t handle,const report_state_t *state)
{ return nvs_set_blob(handle,"state",state,sizeof(*state))==ESP_OK && nvs_commit(handle)==ESP_OK; }

esp_err_t settings_report_config_load(tracker_config_t *config)
{
    if(!config)return ESP_ERR_INVALID_ARG;
    nvs_handle_t handle;esp_err_t error=nvs_open("tracker",NVS_READONLY,&handle);
    if(error!=ESP_OK)return error;
    report_state_t *state=state_alloc();
    if(!state){nvs_close(handle);return ESP_ERR_NO_MEM;}
    error=state_load(handle,state);
    if(error==ESP_OK)*config=state->config;
    free(state);nvs_close(handle);return error;
}

bool settings_report_config_save(const tracker_config_t *config)
{
    if(!config)return false;
    nvs_handle_t handle;if(nvs_open("tracker",NVS_READWRITE,&handle)!=ESP_OK)return false;
    report_state_t *state=state_alloc();
    if(!state){nvs_close(handle);return false;}
    esp_err_t error=state_load(handle,state);
    if(error!=ESP_OK && error!=ESP_ERR_NVS_NOT_FOUND){free(state);nvs_close(handle);return false;}
    if(error==ESP_ERR_NVS_NOT_FOUND)state->version=REPORT_STATE_VERSION;
    state->config=*config;
    bool ok=state_store(handle,state);free(state);nvs_close(handle);return ok;
}

static bool snapshot_valid(const char *snapshot,uint32_t revision,size_t *length)
{
    if(!snapshot)return false;
    size_t size=strlen(snapshot);
    if(!size || size>SETTINGS_REPORT_MAX_BYTES)return false;
    const char *token=strstr(snapshot,"rev=");
    if(!token || (token!=snapshot && token[-1]!=' '))return false;
    token+=4;
    char *end=NULL;unsigned long parsed=strtoul(token,&end,10);
    if(end==token || parsed>UINT32_MAX || (*end && *end!=' ') || parsed!=revision)return false;
    *length=size;return true;
}

static bool add_snapshot(report_state_t *state,const char *snapshot,uint32_t revision,bool expedite)
{
    if(state->count>=REPORT_QUEUE_CAPACITY)return false;
    size_t length;
    if(!snapshot_valid(snapshot,revision,&length))return false;
    report_item_t *item=&state->items[state->count++];
    memset(item,0,sizeof(*item));item->revision=revision;item->length=(uint16_t)length;
    item->total_parts=(uint8_t)((length+REPORT_CHUNK_BYTES-1)/REPORT_CHUNK_BYTES);item->expedite=expedite;
    memcpy(item->snapshot,snapshot,length+1);return item->total_parts<=REPORT_CHUNK_COUNT;
}

bool settings_report_save_config(const tracker_config_t *config,const char *snapshot)
{
    if(!config)return false;
    nvs_handle_t handle;if(nvs_open("tracker",NVS_READWRITE,&handle)!=ESP_OK)return false;
    report_state_t *state=state_alloc();
    if(!state){nvs_close(handle);return false;}
    esp_err_t error=state_load(handle,state);
    bool ok=(error==ESP_OK || error==ESP_ERR_NVS_NOT_FOUND);
    if(error==ESP_ERR_NVS_NOT_FOUND)state->version=REPORT_STATE_VERSION;
    if(ok)ok=add_snapshot(state,snapshot,config->revision,true);
    if(ok){state->config=*config;ok=state_store(handle,state);}
    free(state);nvs_close(handle);return ok;
}

bool settings_report_boot(const tracker_config_t *config,const char *snapshot)
{
    if(!config)return false;
    nvs_handle_t handle;if(nvs_open("tracker",NVS_READWRITE,&handle)!=ESP_OK)return false;
    report_state_t *state=state_alloc();
    if(!state){nvs_close(handle);return false;}
    esp_err_t error=state_load(handle,state);
    bool ok=(error==ESP_OK || error==ESP_ERR_NVS_NOT_FOUND);
    bool needs_store=error==ESP_ERR_NVS_NOT_FOUND;
    if(needs_store)state->version=REPORT_STATE_VERSION;
    bool present=state->reported_valid && state->reported_revision==config->revision;
    for(unsigned i=0;i<state->count;i++)if(state->items[i].revision==config->revision)present=true;
    if(ok && !present){ok=add_snapshot(state,snapshot,config->revision,false);needs_store=ok;}
    if(ok && needs_store){state->config=*config;ok=state_store(handle,state);}
    free(state);nvs_close(handle);return ok;
}

static void hex(const uint8_t *bytes,size_t size,char *out)
{
    for(size_t i=0;i<size;i++)snprintf(out+i*2,3,"%02x",bytes[i]);
}

static void remove_first(report_state_t *state)
{
    if(state->count>1)memmove(state->items,state->items+1,(state->count-1)*sizeof(state->items[0]));
    memset(&state->items[--state->count],0,sizeof(state->items[0]));
}

bool settings_report_poll(void)
{
    nvs_handle_t handle;if(nvs_open("tracker",NVS_READWRITE,&handle)!=ESP_OK)return false;
    report_state_t *state=state_alloc();
    if(!state){nvs_close(handle);return false;}
    if(state_load(handle,state)!=ESP_OK){free(state);nvs_close(handle);return false;}
    bool expedite=false;
    while(state->count) {
        report_item_t *item=&state->items[0];uint8_t hash[32];size_t written=0;char digest[65];
        if(psa_crypto_init()!=PSA_SUCCESS || psa_hash_compute(PSA_ALG_SHA_256,(const uint8_t *)item->snapshot,item->length,hash,sizeof(hash),&written)!=PSA_SUCCESS || written!=sizeof(hash)) {free(state);nvs_close(handle);return false;}
        hex(hash,sizeof(hash),digest);
        while(item->next_part<item->total_parts) {
            unsigned part=item->next_part;
            size_t offset=(size_t)part*REPORT_CHUNK_BYTES;
            size_t chunk_length=item->length-offset;
            if(chunk_length>REPORT_CHUNK_BYTES)chunk_length=REPORT_CHUNK_BYTES;
            char chunk[REPORT_CHUNK_BYTES*2+1],data[256];hex((const uint8_t *)item->snapshot+offset,chunk_length,chunk);
            snprintf(data,sizeof(data),"{\"snapshot\":\"%s\",\"revision\":%" PRIu32 ",\"part\":%u,\"total\":%u,\"chunk\":\"%s\"}",digest,item->revision,part,item->total_parts,chunk);
            if(!journal_append("device","settings_part",NULL,data)){free(state);nvs_close(handle);return false;}
            item->next_part++;
            if(!state_store(handle,state)){free(state);nvs_close(handle);return false;}
        }
        if(item->expedite)expedite=true;
        state->reported_revision=item->revision;state->reported_valid=1;remove_first(state);
        if(!state_store(handle,state)){free(state);nvs_close(handle);return false;}
    }
    free(state);nvs_close(handle);return expedite;
}
