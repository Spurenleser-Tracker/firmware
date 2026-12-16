#pragma once
#include "firmware_identity.h"
#include "ota_signature.h"
#include "cJSON.h"
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <math.h>
#include <time.h>

static inline bool ota_manifest_due(time_t last,time_t now)
{
    return last==0 || now<last || now-last>=3600;
}

typedef struct {
    uint32_t release,size;
    char version[32],sha256[65],path[112],signature[129];
} manifest_t;

static inline bool string_matches(const cJSON *root,const char *key,const char *expected)
{
    cJSON *value=cJSON_GetObjectItemCaseSensitive(root,key);
    return cJSON_IsString(value) && !strcmp(value->valuestring,expected);
}
static inline bool manifest_parse(const char *text,manifest_t *manifest,size_t capacity,size_t minimum_size,uint32_t failed)
{
    cJSON *root=cJSON_ParseWithOpts(text,NULL,true);
    if(!root)return false;
    cJSON *release=cJSON_GetObjectItemCaseSensitive(root,"release"),*size=cJSON_GetObjectItemCaseSensitive(root,"size");
    cJSON *version=cJSON_GetObjectItemCaseSensitive(root,"version"),*sha=cJSON_GetObjectItemCaseSensitive(root,"sha256");
    cJSON *path=cJSON_GetObjectItemCaseSensitive(root,"download_path");
    cJSON *signature=cJSON_GetObjectItemCaseSensitive(root,"signature");
    bool ok=string_matches(root,"signature_algorithm",OTA_SIGNATURE_ALGORITHM) && string_matches(root,"key_id",OTA_SIGNING_KEY_ID) &&
        cJSON_IsString(signature) && strlen(signature->valuestring)==128 && strspn(signature->valuestring,"0123456789abcdef")==128 &&
        string_matches(root,"board_id",TRACKER_BOARD_ID) && string_matches(root,"chip",TRACKER_CHIP) &&
        string_matches(root,"layout_id",TRACKER_LAYOUT_ID) && string_matches(root,"project_name",TRACKER_PROJECT_NAME) &&
        cJSON_IsNumber(release) && isfinite(release->valuedouble) && release->valuedouble>TRACKER_FIRMWARE_RELEASE &&
        release->valuedouble<=UINT32_MAX && floor(release->valuedouble)==release->valuedouble && release->valuedouble!=failed &&
        cJSON_IsNumber(size) && size->valuedouble>=minimum_size && size->valuedouble<=capacity && floor(size->valuedouble)==size->valuedouble &&
        cJSON_IsString(version) && strlen(version->valuestring)>0 && strlen(version->valuestring)<sizeof(manifest->version) &&
        cJSON_IsString(sha) && strlen(sha->valuestring)==64 && strspn(sha->valuestring,"0123456789abcdef")==64 && cJSON_IsString(path);
    if(ok) {
        snprintf(manifest->path,sizeof(manifest->path),"/v1/device/firmware/%s/image",sha->valuestring);
        ok=!strcmp(path->valuestring,manifest->path);
        if(ok) {
            manifest->release=(uint32_t)release->valuedouble;manifest->size=(uint32_t)size->valuedouble;
            strcpy(manifest->sha256,sha->valuestring);strcpy(manifest->version,version->valuestring);strcpy(manifest->signature,signature->valuestring);
        }
    }
    cJSON_Delete(root);return ok;
}

static inline bool compatibility_matches(const firmware_compatibility_t *identity,uint32_t release)
{
    return !memcmp(identity->magic,"SPUROTA1",8) && identity->release==release &&
        memchr(identity->board_id,0,sizeof(identity->board_id)) && !strcmp(identity->board_id,TRACKER_BOARD_ID) &&
        memchr(identity->chip,0,sizeof(identity->chip)) && !strcmp(identity->chip,TRACKER_CHIP) &&
        memchr(identity->layout_id,0,sizeof(identity->layout_id)) && !strcmp(identity->layout_id,TRACKER_LAYOUT_ID);
}
