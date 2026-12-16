#include "ota_policy.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static cJSON *offer(void)
{
    cJSON *root=cJSON_CreateObject();
    cJSON_AddStringToObject(root,"board_id",TRACKER_BOARD_ID);
    cJSON_AddStringToObject(root,"chip",TRACKER_CHIP);
    cJSON_AddStringToObject(root,"layout_id",TRACKER_LAYOUT_ID);
    cJSON_AddStringToObject(root,"project_name",TRACKER_PROJECT_NAME);
    cJSON_AddStringToObject(root,"version","0.9.1");
    cJSON_AddStringToObject(root,"signature_algorithm",OTA_SIGNATURE_ALGORITHM);
    cJSON_AddStringToObject(root,"key_id",OTA_SIGNING_KEY_ID);
    char signature[129];memset(signature,'0',128);signature[128]=0;cJSON_AddStringToObject(root,"signature",signature);
    cJSON_AddNumberToObject(root,"release",TRACKER_FIRMWARE_RELEASE+1);
    cJSON_AddNumberToObject(root,"size",1000000);
    cJSON_AddStringToObject(root,"sha256","0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    cJSON_AddStringToObject(root,"download_path","/v1/device/firmware/0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef/image");
    return root;
}
static bool accepts(cJSON *root,uint32_t failed)
{
    char *text=cJSON_PrintUnformatted(root);manifest_t result={0};
    bool accepted=manifest_parse(text,&result,2000000,396,failed);
    free(text);return accepted;
}
int main(void)
{
    const time_t start=1760000000;
    assert(ota_manifest_due(0,start));
    assert(!ota_manifest_due(start,start));
    assert(!ota_manifest_due(start,start+3599));
    assert(ota_manifest_due(start,start+3600));
    assert(ota_manifest_due(start,start+7200));
    assert(ota_manifest_due(start,start-3600));
    cJSON *root=offer();
    assert(accepts(root,0));assert(!accepts(root,TRACKER_FIRMWARE_RELEASE+1));cJSON_Delete(root);
    const char *identities[]={"board_id","chip","layout_id","project_name","signature_algorithm","key_id","signature"};
    for(unsigned i=0;i<sizeof(identities)/sizeof(identities[0]);i++) {
        root=offer();cJSON_ReplaceItemInObjectCaseSensitive(root,identities[i],cJSON_CreateString("foreign"));
        assert(!accepts(root,0));cJSON_Delete(root);
    }
    const double releases[]={0,TRACKER_FIRMWARE_RELEASE-1,TRACKER_FIRMWARE_RELEASE,TRACKER_FIRMWARE_RELEASE+0.5,4294967296.0};
    for(unsigned i=0;i<sizeof(releases)/sizeof(releases[0]);i++) {
        root=offer();cJSON_ReplaceItemInObjectCaseSensitive(root,"release",cJSON_CreateNumber(releases[i]));
        assert(!accepts(root,0));cJSON_Delete(root);
    }
    root=offer();cJSON_DeleteItemFromObjectCaseSensitive(root,"signature");assert(!accepts(root,0));cJSON_Delete(root);
    const double sizes[]={0,395,1000000.5,2000001};
    for(unsigned i=0;i<sizeof(sizes)/sizeof(sizes[0]);i++) {
        root=offer();cJSON_ReplaceItemInObjectCaseSensitive(root,"size",cJSON_CreateNumber(sizes[i]));
        assert(!accepts(root,0));cJSON_Delete(root);
    }
    const char *paths[]={"https://evil.test/image","//evil.test/image","/v1/device/firmware/other/image","/v1/device/firmware/../image"};
    for(unsigned i=0;i<sizeof(paths)/sizeof(paths[0]);i++) {
        root=offer();cJSON_ReplaceItemInObjectCaseSensitive(root,"download_path",cJSON_CreateString(paths[i]));
        assert(!accepts(root,0));cJSON_Delete(root);
    }
    root=offer();cJSON_ReplaceItemInObjectCaseSensitive(root,"sha256",cJSON_CreateString("BAD"));
    assert(!accepts(root,0));cJSON_Delete(root);
    manifest_t result={0};assert(!manifest_parse("{} {}",&result,2000000,396,0));
    firmware_compatibility_t identity={.magic={'S','P','U','R','O','T','A','1'},.board_id=TRACKER_BOARD_ID,.chip=TRACKER_CHIP,
        .layout_id=TRACKER_LAYOUT_ID,.release=800};
    assert(sizeof(identity)==108 && compatibility_matches(&identity,800));
    assert(!compatibility_matches(&identity,801));
    identity.magic[0]='X';assert(!compatibility_matches(&identity,800));identity.magic[0]='S';
    strcpy(identity.layout_id,"wrong_layout");assert(!compatibility_matches(&identity,800));
    strcpy(identity.layout_id,TRACKER_LAYOUT_ID);
    strcpy(identity.board_id,"wrong_board");assert(!compatibility_matches(&identity,800));
    strcpy(identity.board_id,TRACKER_BOARD_ID);
    strcpy(identity.chip,"esp32s3");assert(!compatibility_matches(&identity,800));
    memset(identity.chip,'x',sizeof(identity.chip));assert(!compatibility_matches(&identity,800));
    puts("PASS: OTA identity, monotonic release, failed release, partition bounds and exact download path");
}
