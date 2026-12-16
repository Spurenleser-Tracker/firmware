#include "cloud.h"
#include "nvs.h"
#include "esp_random.h"
#include "psa/crypto.h"
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef struct {char token[69],claim[39];uint8_t claimed;} credentials_t;
static credentials_t credentials;
static char legacy_token[128];
static uint8_t key[32];
static bool ready,automatic;
static atomic_bool registered,claimed;

static esp_err_t save(const credentials_t *value)
{
    nvs_handle_t handle;
    esp_err_t error=nvs_open("cloud",NVS_READWRITE,&handle);
    if(error!=ESP_OK)return error;
    error=nvs_set_blob(handle,"identity",value,sizeof(*value));
    if(error==ESP_OK)error=nvs_commit(handle);
    nvs_close(handle);return error;
}
static void secret(const char *prefix,unsigned bytes,char *out)
{
    uint8_t entropy[32];esp_fill_random(entropy,bytes);
    strcpy(out,prefix);size_t start=strlen(prefix);
    for(unsigned i=0;i<bytes;i++)snprintf(out+start+i*2,3,"%02x",entropy[i]);
    memset(entropy,0,sizeof(entropy));
}
esp_err_t cloud_init(void)
{
    ready=false;automatic=false;atomic_store(&registered,false);atomic_store(&claimed,false);
    nvs_handle_t handle;
    esp_err_t error=nvs_open("cloud",NVS_READWRITE,&handle);
    if(error!=ESP_OK)return error;
    size_t size=sizeof(legacy_token);
    error=nvs_get_str(handle,"device_token",legacy_token,&size);
    if(error==ESP_OK) {
        size=sizeof(key);error=nvs_get_blob(handle,"claim_key",key,&size);
        nvs_close(handle);
        ready=error==ESP_OK && size==sizeof(key) && !strncmp(legacy_token,"dev_",4);
        atomic_store(&registered,ready);
        return ready?ESP_OK:ESP_FAIL;
    }
    if(error!=ESP_ERR_NVS_NOT_FOUND){nvs_close(handle);return error;}
    size=sizeof(credentials);
    error=nvs_get_blob(handle,"identity",&credentials,&size);
    nvs_close(handle);
    if(error==ESP_ERR_NVS_NOT_FOUND) {
        memset(&credentials,0,sizeof(credentials));
        secret("dev_",32,credentials.token);secret("claim_",16,credentials.claim);
        error=save(&credentials);size=sizeof(credentials);
    }
    if(error!=ESP_OK)return error;
    if(size!=sizeof(credentials) || credentials.token[68] || credentials.claim[38] || credentials.claimed>1 ||
       strncmp(credentials.token,"dev_",4) || strspn(credentials.token+4,"0123456789abcdef")!=64 ||
       strncmp(credentials.claim,"claim_",6) || strspn(credentials.claim+6,"0123456789abcdef")!=32)return ESP_FAIL;
    size_t written=0;
    if(psa_crypto_init()!=PSA_SUCCESS || psa_hash_compute(PSA_ALG_SHA_256,(const uint8_t *)credentials.token,
       strlen(credentials.token),key,sizeof(key),&written)!=PSA_SUCCESS || written!=32)return ESP_FAIL;
    ready=true;automatic=true;
    atomic_store(&claimed,credentials.claimed!=0);atomic_store(&registered,credentials.claimed!=0);
    return ESP_OK;
}
bool cloud_token(char *out,unsigned capacity)
{
    const char *token=automatic?credentials.token:legacy_token;
    if(!ready || strlen(token)>=capacity)return false;
    strcpy(out,token);return true;
}
bool cloud_key(uint8_t out[32]) {if(!ready)return false;memcpy(out,key,32);return true;}
bool cloud_automatic(void) {return ready && automatic;}
bool cloud_registered(void) {return atomic_load(&registered);}
bool cloud_claimed(void) {return atomic_load(&claimed);}
const char *cloud_claim_code(void) {return ready && automatic?credentials.claim:"";}
bool cloud_confirm(bool linked)
{
    if(linked && !atomic_load(&claimed)) {
        credentials_t next=credentials;next.claimed=1;
        if(save(&next)!=ESP_OK)return false;
        atomic_store(&claimed,true);
    }
    atomic_store(&registered,true);return true;
}
