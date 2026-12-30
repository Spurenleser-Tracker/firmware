#include "runtime.h"
#include "cloud.h"
#include "storage.h"
#include "nvs.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>

static bool automatic_cloud,registered_cloud,claimed_cloud;
esp_err_t cloud_init(void) {return ESP_OK;}
bool cloud_key(uint8_t out[32]) {memset(out,0xcd,32);return true;}
bool cloud_automatic(void) {return automatic_cloud;}
bool cloud_registered(void) {return registered_cloud;}
bool cloud_claimed(void) {return claimed_cloud;}
const char *cloud_claim_code(void) {return "claim_0123456789abcdef0123456789abcdef";}
static tracker_config_t saved;
static unsigned char report_state[4096],pending_report_state[4096];
static size_t report_state_size,pending_report_state_size;
static unsigned report_events;
static bool fail_report_commit;
static int fail_report_after=-1;
static char last_report[256];
static char report_records[128][256];
esp_err_t esp_read_mac(uint8_t *mac,int type) {(void)type;memset(mac,0x12,6);return ESP_OK;}
esp_err_t nvs_open(const char *name,int mode,nvs_handle_t *handle) {(void)name;(void)mode;*handle=1;return ESP_OK;}
esp_err_t nvs_get_blob(nvs_handle_t handle,const char *name,void *out,size_t *size)
{
    (void)handle;
    if(!strcmp(name,"claim_key")){assert(*size==32);memset(out,0xcd,32);return ESP_OK;}
    if(strcmp(name,"state") || !report_state_size)return ESP_ERR_NVS_NOT_FOUND;
    if(!out){*size=report_state_size;return ESP_OK;}
    if(*size<report_state_size){*size=report_state_size;return ESP_ERR_INVALID_ARG;}
    memcpy(out,report_state,report_state_size);*size=report_state_size;return ESP_OK;
}
void nvs_close(nvs_handle_t handle) {(void)handle;}
int uploader_last_status(void) {return 200;}
static int64_t clock_us;
int64_t esp_timer_get_time(void) {return clock_us;}
void esp_fill_random(void *out,size_t n) {static unsigned counter;memset(out,++counter,n);}
esp_err_t config_load(tracker_config_t *c) {*c=saved;return 0;}
bool config_save(const tracker_config_t *c) {saved=*c;return true;}
esp_err_t nvs_set_blob(nvs_handle_t handle,const char *name,const void *data,size_t size)
{
    (void)handle;
    if(strcmp(name,"state") || size>sizeof(pending_report_state))return ESP_FAIL;
    memcpy(pending_report_state,data,size);pending_report_state_size=size;
    return ESP_OK;
}
esp_err_t nvs_commit(nvs_handle_t handle)
{
    (void)handle;if(fail_report_commit)return ESP_FAIL;
    memcpy(report_state,pending_report_state,pending_report_state_size);report_state_size=pending_report_state_size;
    memcpy(&saved,report_state+sizeof(uint32_t),sizeof(saved));return ESP_OK;
}
bool journal_append(const char *source,const char *type,const char *utc,const char *data)
{
    (void)utc;assert(!strcmp(source,"device") && !strcmp(type,"settings_part"));
    if(fail_report_after==0)return false;
    if(fail_report_after>0)fail_report_after--;
    assert(report_events<128 && strlen(data)<sizeof(last_report));strcpy(last_report,data);strcpy(report_records[report_events++],data);return true;
}
bool pin_hash(const uint8_t salt[16],const char *pin,uint8_t out[32])
{return PKCS5_PBKDF2_HMAC(pin,(int)strlen(pin),salt,16,10000,EVP_sha256(),32,out)==1;}
bool auth_mac(const uint8_t key[32],const char *text,uint8_t out[32])
{unsigned n;return HMAC(EVP_sha256(),key,32,(const unsigned char *)text,strlen(text),out,&n)!=NULL && n==32;}
static void encode(const uint8_t *bytes,char *hex)
{for(unsigned i=0;i<32;i++)snprintf(hex+i*2,3,"%02x",bytes[i]);}
static void request(const uint8_t key[32],const char *nonce,unsigned seq,const char *command,char *out)
{
    char signed_text[512],hex[65];uint8_t mac[32];
    snprintf(signed_text,sizeof(signed_text),"C\n%s\n%u\n%s",nonce,seq,command);
    assert(auth_mac(key,signed_text,mac));encode(mac,hex);
    snprintf(out,512,"SEC %u %s %s",seq,hex,command);
}
static unsigned check_report_snapshot(unsigned first,uint32_t revision,char *snapshot)
{
    char expected_hash[65]={0},actual_hash[65];size_t used=0;unsigned total=0;
    for(unsigned index=0;;index++) {
        char hash[65],chunk[97];unsigned record_revision,part,parts;
        int fields=sscanf(report_records[first+index],"{\"snapshot\":\"%64[0-9a-f]\",\"revision\":%u,\"part\":%u,\"total\":%u,\"chunk\":\"%96[0-9a-f]\"}",hash,&record_revision,&part,&parts,chunk);
        assert(fields==5 && record_revision==revision && part==index && parts>0 && parts<=24);
        if(!index){strcpy(expected_hash,hash);total=parts;}
        assert(!strcmp(hash,expected_hash) && parts==total && index<total);
        size_t hex_size=strlen(chunk);assert(!(hex_size&1) && hex_size<=96);
        size_t bytes=hex_size/2;if(index+1<total)assert(bytes==48);else assert(bytes>0 && bytes<=48);
        assert(used+bytes<=SETTINGS_REPORT_MAX_BYTES);
        for(size_t i=0;i<bytes;i++) {
            unsigned value;assert(sscanf(chunk+i*2,"%2x",&value)==1);snapshot[used++]=(char)value;
        }
        if(index+1==total)break;
    }
    snapshot[used]=0;assert(strstr(snapshot,"OK settings=1 ") && !strstr(snapshot,"SecretValue"));
    uint8_t digest[32];assert(SHA256((const uint8_t *)snapshot,used,digest));
    for(unsigned i=0;i<32;i++)snprintf(actual_hash+i*2,3,"%02x",digest[i]);
    assert(!strcmp(actual_hash,expected_hash));
    char revision_text[24];snprintf(revision_text,sizeof(revision_text),"rev=%u",revision);assert(strstr(snapshot,revision_text));
    return total;
}
int main(void)
{
    tracker_defaults(&saved);memset(saved.ble_key,0xab,32);runtime_init();
    assert(!runtime_settings_report_poll() && report_events>0);
    char snapshot[SETTINGS_REPORT_MAX_BYTES+1];check_report_snapshot(0,0,snapshot);
    char reply[512],wire[512],nonce[33];
    runtime_usb("HELLO",reply,sizeof(reply));assert(strstr(reply,"setup=1 id=121212121212"));
    runtime_usb("SET SERVER https://test.invalid",reply,sizeof(reply));assert(strstr(reply,"SETUP_REQUIRED"));
    runtime_usb("SET OWNER +12025550123",reply,sizeof(reply));assert(strstr(reply,"OWNER_AND_PIN_REQUIRED"));
    runtime_usb("GET CLAIM",reply,sizeof(reply));assert(strstr(reply,"SETUP_REQUIRED"));
    runtime_sim_number("+12025550123");
    runtime_ble(1,"IDENTIFY",reply,sizeof(reply));assert(strstr(reply,"id=121212121212 cloud=1 auto=0 sim_phone=+12025550123"));
    runtime_ble(1,"CLAIM bad",reply,sizeof(reply));assert(strstr(reply,"ERR CHALLENGE"));
    const char *claim="CLAIM 0000000000000000000000000000000000000000000000000000000000000000";
    uint8_t claim_key[32],proof[32];char expected[65];memset(claim_key,0xcd,32);
    assert(auth_mac(claim_key,"spurtrak-claim\n0000000000000000000000000000000000000000000000000000000000000000",proof));encode(proof,expected);
    runtime_ble(1,claim,reply,sizeof(reply));assert(strstr(reply,expected));
    unsigned report_start=report_events;
    runtime_ble(1,"OWNER SET +12025550123 PIN 87654321",reply,sizeof(reply));assert(strstr(reply,"OK SAVED"));assert(runtime_settings_report_poll());
    check_report_snapshot(report_start,1,snapshot);unsigned report_count=report_events;assert(!runtime_settings_report_poll() && report_events==report_count);
    runtime_usb("GET PHONES",reply,sizeof(reply));assert(strstr(reply,"AUTH_REQUIRED"));
    runtime_usb("AUTH 87654321 GET PHONES",reply,sizeof(reply));assert(strstr(reply,"owner=+12025550123"));
    runtime_usb("SET PIN 123456",reply,sizeof(reply));assert(strstr(reply,"AUTH_REQUIRED"));
    for(int i=0;i<5;i++){
        runtime_usb("AUTH 000000 SET PIN 123456",reply,sizeof(reply));assert(strstr(reply,"AUTH_FAILED"));
    }
    runtime_usb("AUTH 87654321 GET PHONES",reply,sizeof(reply));assert(strstr(reply,"AUTH_BLOCKED"));
    runtime_ble(1,claim,reply,sizeof(reply));assert(strstr(reply,"AUTH_REQUIRED"));
    runtime_ble(1,"GET CONFIG",reply,sizeof(reply));assert(strstr(reply,"AUTH_REQUIRED"));
    runtime_ble(1,"CHALLENGE",reply,sizeof(reply));
    assert(strstr(reply,"setup=0"));assert(sscanf(strstr(reply,"nonce="),"nonce=%32s",nonce)==1);
    uint8_t key[32];memcpy(key,saved.ble_key,32);
    request(key,nonce,1,"GET CONFIG",wire);runtime_ble(1,wire,reply,sizeof(reply));assert(strstr(reply," OK rev=1"));
    runtime_ble(1,wire,reply,sizeof(reply));assert(strstr(reply,"AUTH_REQUIRED"));
    request(key,nonce,2,"SET RECORD_INTERVAL 20",wire);wire[strlen(wire)-1]='1';
    runtime_ble(1,wire,reply,sizeof(reply));assert(strstr(reply,"AUTH_FAILED"));assert(saved.record_seconds==10);
    request(saved.pin_hash,nonce,2,"GET BLEKEY",wire);runtime_ble(1,wire,reply,sizeof(reply));assert(strstr(reply,"AUTH_FAILED"));
    report_start=report_events;
    request(key,nonce,2,"SET RECORD_INTERVAL 20",wire);runtime_ble(1,wire,reply,sizeof(reply));assert(strstr(reply,"OK SAVED"));assert(saved.record_seconds==20);assert(runtime_settings_report_poll());
    check_report_snapshot(report_start,2,snapshot);
    runtime_ble(2,wire,reply,sizeof(reply));assert(strstr(reply,"AUTH_REQUIRED"));
    runtime_ble(2,"CHALLENGE",reply,sizeof(reply));assert(sscanf(strstr(reply,"nonce="),"nonce=%32s",nonce)==1);
    clock_us=1800LL*1000000;request(key,nonce,1,"STATUS",wire);runtime_ble(2,wire,reply,sizeof(reply));assert(strstr(reply,"AUTH_REQUIRED"));
    automatic_cloud=true;
    runtime_sms("+12025550124","GET CLAIM",reply,sizeof(reply));assert(!strcmp(reply,"ERR FORBIDDEN"));
    runtime_sms("+12025550123","GET CLAIM",reply,sizeof(reply));assert(strstr(reply,"REGISTRATION_PENDING") && !strstr(reply,"claim_"));
    assert(runtime_settings_report_poll());
    registered_cloud=true;
    runtime_usb("AUTH 87654321 GET CLAIM",reply,sizeof(reply));assert(strstr(reply,"claim=claim_"));
    runtime_usb("AUTH 87654321 UPLOAD NOW",reply,sizeof(reply));assert(strstr(reply,"UPLOAD_QUEUED"));
    assert(runtime_settings_report_poll());
    runtime_sms("+12025550123"," get  claim\r\n",reply,sizeof(reply));assert(strstr(reply,"id=121212121212 claim=claim_"));
    claimed_cloud=true;
    runtime_sms("+12025550123","GET CLAIM",reply,sizeof(reply));assert(strstr(reply,"ALREADY_CLAIMED") && !strstr(reply,"claim_"));
    runtime_sms("+12025550124","UPLOAD NOW",reply,sizeof(reply));assert(strstr(reply,"FORBIDDEN"));
    runtime_sms("+12025550123","UPLOAD NOW",reply,sizeof(reply));assert(strstr(reply,"UPLOAD_QUEUED"));
    assert(runtime_settings_report_poll());assert(!runtime_settings_report_poll());
    runtime_sms("+12025550123","GET BLEKEY",reply,sizeof(reply));assert(strstr(reply,"OK ble_key=abab"));
    runtime_sms("+12025550124","AUTH 87654321",reply,sizeof(reply));assert(strstr(reply,"OK AUTH"));
    runtime_sms("+12025550124","GET BLEKEY",reply,sizeof(reply));assert(strstr(reply,"FORBIDDEN"));
    runtime_ble(3,"CHALLENGE",reply,sizeof(reply));assert(sscanf(strstr(reply,"nonce="),"nonce=%32s",nonce)==1);
    report_start=report_events;
    request(key,nonce,1,"SET BLE_KEY 00112233445566778899aabbccddeeff00112233445566778899aabbccddeeff",wire);
    runtime_ble(3,wire,reply,sizeof(reply));assert(strstr(reply,"OK SAVED"));assert(runtime_settings_report_poll());
    check_report_snapshot(report_start,3,snapshot);
    request(key,nonce,2,"STATUS",wire);runtime_ble(3,wire,reply,sizeof(reply));assert(strstr(reply,"AUTH_FAILED"));
    request(saved.ble_key,nonce,2,"STATUS",wire);runtime_ble(3,wire,reply,sizeof(reply));assert(strstr(reply,"OK setup=0"));
    runtime_server("GET BLEKEY",reply,sizeof(reply));assert(strstr(reply,"ERR UNSUPPORTED"));
    report_start=report_events;
    runtime_server("SET RECORD_INTERVAL 30 SEND_INTERVAL 40",reply,sizeof(reply));assert(strstr(reply,"OK settings=1"));assert(saved.record_seconds==30 && saved.send_seconds==40);assert(runtime_settings_report_poll());check_report_snapshot(report_start,4,snapshot);
    report_start=report_events;
    runtime_server("SET RECORD_INTERVAL 30",reply,sizeof(reply));assert(strstr(reply,"OK settings=1"));assert(saved.record_seconds==30);assert(runtime_settings_report_poll());check_report_snapshot(report_start,5,snapshot);
    report_start=report_events;
    runtime_server("SET APN MyAPN APN_USER CaseUser APN_PASS SecretValue",reply,sizeof(reply));assert(strstr(reply,"apn=MyAPN") && strstr(reply,"user=CaseUser") && strstr(reply,"pass_set=1") && !strstr(reply,"SecretValue"));assert(runtime_settings_report_poll());check_report_snapshot(report_start,6,snapshot);
    report_start=report_events;
    runtime_server("SET ROAMING ON",reply,sizeof(reply));assert(strstr(reply,"OK settings=1"));
    runtime_server("SET PHONE2 +12025550126",reply,sizeof(reply));assert(strstr(reply,"OK settings=1"));
    uint32_t full_revision=saved.revision;
    runtime_server("SET BT OFF",reply,sizeof(reply));assert(strstr(reply,"STORAGE") && saved.revision==full_revision);
    assert(runtime_settings_report_poll());
    unsigned first_parts=check_report_snapshot(report_start,7,snapshot);
    check_report_snapshot(report_start+first_parts,8,snapshot);
    assert(!runtime_settings_report_poll());
    full_revision=saved.revision;fail_report_commit=true;
    runtime_server("SET ROAMING OFF",reply,sizeof(reply));assert(strstr(reply,"STORAGE") && saved.revision==full_revision);
    fail_report_commit=false;
    report_start=report_events;
    runtime_server("SET ROAMING OFF",reply,sizeof(reply));assert(strstr(reply,"OK settings=1"));
    fail_report_after=1;assert(!runtime_settings_report_poll());fail_report_after=-1;
    assert(report_events==report_start+1);
    tracker_config_t restored;assert(settings_report_config_load(&restored)==ESP_OK && restored.revision==saved.revision && restored.record_seconds==saved.record_seconds);
    assert(runtime_settings_report_poll());check_report_snapshot(report_start,9,snapshot);
    report_count=report_events;assert(!runtime_settings_report_poll() && report_events==report_count);
    runtime_server("GET SETTINGS",reply,sizeof(reply));assert(strstr(reply,"owner=+12025550123") && strstr(reply,"record=30"));
    runtime_server("SET BLE_KEY 001122",reply,sizeof(reply));assert(strstr(reply,"ERR UNSUPPORTED"));
    uint32_t revision=saved.revision;runtime_server("SET RECORD_INTERVAL 35 SEND_INTERVAL 0",reply,sizeof(reply));assert(strstr(reply,"ERR") && saved.revision==revision && saved.record_seconds==30);
    runtime_server("STATUS",reply,sizeof(reply));assert(strstr(reply,"OK setup=0"));
    runtime_battery(3800,50,300,300,false);
    runtime_server("GET SETTINGS",reply,sizeof(reply));assert(strstr(reply,"power=auto") && strstr(reply,"record=300 send=300") && strstr(reply,"battery_percent=50"));
    runtime_server("SET RECORD_INTERVAL 15",reply,sizeof(reply));assert(strstr(reply,"ERR") && saved.revision==revision);
    runtime_server("SET BT OFF SEND_INTERVAL 15",reply,sizeof(reply));assert(strstr(reply,"ERR") && saved.revision==revision);
    runtime_sms("+12025550123","SET SEND_INTERVAL 15",reply,sizeof(reply));assert(strstr(reply,"Ничего не изменено") && saved.revision==revision);
    request(saved.ble_key,nonce,3,"SET RECORD_INTERVAL 15",wire);runtime_ble(3,wire,reply,sizeof(reply));assert(strstr(reply,"ERR") && saved.revision==revision);
    runtime_sms("+12025550123","STATUS",reply,sizeof(reply));assert(strstr(reply,"3800") && strstr(reply,"50%"));
    runtime_battery(3800,50,30,120,false);runtime_server("GET SETTINGS",reply,sizeof(reply));assert(strstr(reply,"record=30 send=120"));
    runtime_battery(284,-1,120,120,true);
    runtime_server("GET SETTINGS",reply,sizeof(reply));
    assert(strstr(reply,"record=120 send=120") && strstr(reply,"external_power=1"));
    runtime_battery(3790,48,900,900,false);runtime_server("GET SETTINGS",reply,sizeof(reply));assert(strstr(reply,"record=900 send=900"));
    runtime_sleep_state_t retained;
    runtime_sms("+12025550124","AUTH 87654321",reply,sizeof(reply));assert(strstr(reply,"OK AUTH"));
    for(unsigned i=0;i<5;i++)runtime_sms("+12025550125","AUTH 000000",reply,sizeof(reply));
    runtime_save_sleep(&retained,300);clock_us=0;runtime_resume_sleep(&retained);
    runtime_sms("+12025550124","STATUS",reply,sizeof(reply));assert(strstr(reply,"Трекер работает"));
    runtime_sms("+12025550125","AUTH 87654321",reply,sizeof(reply));assert(!reply[0]);
    clock_us=1501LL*1000000;runtime_sms("+12025550124","STATUS",reply,sizeof(reply));assert(strstr(reply,"AUTH required"));
    runtime_quiesce();runtime_ble(3,"CHALLENGE",reply,sizeof(reply));assert(strstr(reply,"SLEEPING"));
    uint32_t before=saved.revision;
    runtime_server("SET EXT_RECORD 30 EXT_MOVING_RECORD 10 EXT_SEND 120 BAT_RECORD 60 BAT_MOVING_RECORD 90 BAT_SEND_EVERY 2 LOW_RECORD 900 LOW_SEND_EVERY 1 LOW_BATTERY 50",reply,sizeof(reply));
    assert(strstr(reply,"OK settings=1") && strstr(reply,"ext_send=120") && strstr(reply,"bat_record=60 bat_send_every=2"));
    assert(strstr(reply,"bat_moving_record=90"));
    assert(saved.revision==before+1 && saved.timing.low_send_every==1 && saved.timing.ext_record==30);
    runtime_server("SET EXT_MOVING_RECORD 1",reply,sizeof(reply));assert(strstr(reply,"ERR") && saved.revision==before+1);
    runtime_server("SET LOW_BATTERY 100",reply,sizeof(reply));assert(strstr(reply,"ERR") && saved.revision==before+1);
    runtime_server("GET TIMING",reply,sizeof(reply));assert(!strcmp(reply,"OK ext_record=30 ext_moving_record=10 ext_send=120 bat_record=60 bat_send_every=2 low_record=900 low_send_every=1 low_battery=50 bat_moving_record=90"));
    {
        // Preserve earlier settings and resume a partially transmitted report after migration.
        typedef struct {uint32_t revision;uint16_t length,next_part;uint8_t total_parts,expedite;char snapshot[SETTINGS_REPORT_MAX_BYTES+1];} item_v1_t;
        typedef struct {uint32_t version;tracker_config_v3_t config;uint32_t reported_revision;uint8_t reported_valid,count;item_v1_t items[2];} state_v1_t;
        typedef struct {uint32_t version;tracker_config_v3_t config;uint32_t timing[8];uint32_t reported_revision;uint8_t reported_valid,count;item_v1_t items[2];} state_v2_t;
        static state_v2_t previous;
        previous.version=2;memcpy(&previous.config,&saved,sizeof(previous.config));
        previous.config.version=4;previous.config.revision=81;
        memcpy(previous.timing,&saved.timing,sizeof(previous.timing));
        previous.reported_revision=80;previous.reported_valid=1;previous.count=1;
        previous.items[0]=(item_v1_t){.revision=81,.next_part=1,.total_parts=2,
            .snapshot="OK settings=1 rev=81 bat_record=300 bat_send_every=4"};
        previous.items[0].length=strlen(previous.items[0].snapshot);
        memcpy(report_state,&previous,sizeof(previous));report_state_size=sizeof(previous);
        tracker_config_t migrated;assert(settings_report_config_load(&migrated)==ESP_OK);
        assert(tracker_config_valid(&migrated) && migrated.revision==82 && migrated.timing.bat_moving_record==60);
        assert(!memcmp(previous.timing,&migrated.timing,sizeof(previous.timing)));
        assert(!memcmp(migrated.ble_key,saved.ble_key,32) && !strcmp(migrated.phones[0],saved.phones[0]));
        assert(settings_report_boot(&migrated,"rev=82 bat_moving_record=60"));
        unsigned start=report_events;
        settings_report_poll();
        assert(report_events==start+2 && strstr(report_records[start],"\"revision\":81") && strstr(report_records[start+1],"\"revision\":82"));
        assert(strstr(report_records[start],"\"part\":1"));
        assert(settings_report_config_load(&migrated)==ESP_OK && migrated.revision==82);
        static state_v1_t old;memset(&old,0,sizeof(old));
        old.version=1;memcpy(&old.config,&saved,sizeof(old.config));old.config.version=3;old.config.revision=77;
        old.reported_revision=77;old.reported_valid=1;
        memcpy(report_state,&old,sizeof(old));report_state_size=sizeof(old);
        tracker_config_t upgraded;assert(settings_report_config_load(&upgraded)==ESP_OK);
        assert(upgraded.version==TRACKER_VERSION && upgraded.revision==77 && !strcmp(upgraded.phones[0],saved.phones[0]));
        assert(!memcmp(upgraded.ble_key,saved.ble_key,32) && tracker_config_valid(&upgraded));
        assert(upgraded.timing.ext_send==600 && upgraded.timing.bat_send_every==4 && upgraded.timing.low_record==900);
        assert(settings_report_config_save(&upgraded) && report_state_size!=sizeof(old));
        tracker_config_t again;assert(settings_report_config_load(&again)==ESP_OK && !memcmp(&again,&upgraded,sizeof(again)));
    }
    puts("PASS: BLE auth, settings snapshot chunks, redaction, bounded atomic outbox, PIN handling");
}
