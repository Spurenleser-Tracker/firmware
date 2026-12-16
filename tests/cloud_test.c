#include "cloud.h"
#include "nvs.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <openssl/sha.h>
static unsigned char saved[256],pending[256];
static size_t saved_size,pending_size;
static bool legacy,fail_commit;
static unsigned random_calls;
esp_err_t nvs_open(const char *name,int mode,nvs_handle_t *handle) {(void)mode;assert(!strcmp(name,"cloud"));*handle=1;return ESP_OK;}
void nvs_close(nvs_handle_t handle) {(void)handle;}
esp_err_t nvs_get_str(nvs_handle_t handle,const char *name,char *out,size_t *size)
{
    (void)handle;assert(!strcmp(name,"device_token"));
    if(!legacy)return ESP_ERR_NVS_NOT_FOUND;
    assert(*size>16);strcpy(out,"dev_legacy_token");*size=17;return ESP_OK;
}
esp_err_t nvs_get_blob(nvs_handle_t handle,const char *name,void *out,size_t *size)
{
    (void)handle;
    if(legacy){assert(!strcmp(name,"claim_key") && *size==32);memset(out,0xab,32);return ESP_OK;}
    assert(!strcmp(name,"identity"));if(!saved_size)return ESP_ERR_NVS_NOT_FOUND;
    assert(*size>=saved_size);memcpy(out,saved,saved_size);*size=saved_size;return ESP_OK;
}
esp_err_t nvs_set_blob(nvs_handle_t handle,const char *name,const void *data,size_t size)
{
    (void)handle;assert(!strcmp(name,"identity") && size<=sizeof(pending));
    memcpy(pending,data,size);pending_size=size;return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t handle)
{
    (void)handle;if(fail_commit)return ESP_FAIL;
    memcpy(saved,pending,pending_size);saved_size=pending_size;return ESP_OK;
}
void esp_fill_random(void *out,size_t n) {memset(out,++random_calls,n);}
int main(void)
{
    char first[128],second[128],claim[39];uint8_t key[32],expected[32];
    fail_commit=true;assert(cloud_init()!=ESP_OK && !cloud_token(first,sizeof(first)));
    fail_commit=false;assert(cloud_init()==ESP_OK && cloud_automatic() && !cloud_registered());
    assert(cloud_token(first,sizeof(first)) && strlen(first)==68);strcpy(claim,cloud_claim_code());assert(strlen(claim)==38);
    assert(cloud_key(key));assert(SHA256((const uint8_t *)first,strlen(first),expected));assert(!memcmp(key,expected,32));
    unsigned generated=random_calls;
    assert(cloud_init()==ESP_OK && cloud_token(second,sizeof(second)));assert(!strcmp(first,second) && !strcmp(claim,cloud_claim_code()) && random_calls==generated);
    assert(cloud_confirm(false) && cloud_registered() && !cloud_claimed());
    fail_commit=true;assert(!cloud_confirm(true) && !cloud_claimed());fail_commit=false;
    assert(cloud_confirm(true));assert(cloud_init()==ESP_OK && cloud_claimed() && cloud_registered());
    assert(cloud_token(second,sizeof(second)) && !strcmp(first,second));
    saved[0]='x';assert(cloud_init()!=ESP_OK && random_calls==generated);
    legacy=true;assert(cloud_init()==ESP_OK && !cloud_automatic());assert(cloud_token(second,sizeof(second)) && !strcmp(second,"dev_legacy_token"));
    assert(cloud_key(key) && key[0]==0xab && random_calls==generated && !cloud_claim_code()[0]);
    puts("cloud tests passed");return 0;
}
