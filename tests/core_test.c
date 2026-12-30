#include "tracker.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <openssl/evp.h>

static bool fail_save;
static unsigned saves;
static tracker_config_t persisted;
static bool save_config(const tracker_config_t *c)
{
    ++saves;
    if (fail_save) return false;
    persisted = *c;
    return true;
}
static bool hash_pin(const uint8_t salt[16], const char *pin, uint8_t out[32])
{
    return PKCS5_PBKDF2_HMAC(pin, (int)strlen(pin), salt, 16, 10000, EVP_sha256(), 32, out) == 1;
}
static tracker_t fresh(void)
{
    tracker_t t = {.save = save_config, .hash = hash_pin};
    tracker_defaults(&t.config);
    fail_save = false;
    return t;
}
static char reply[512];
static void sms(tracker_t *t, const char *phone, uint64_t now, const char *command)
{
    tracker_command(t, (tracker_origin_t){CHANNEL_SMS, phone, false}, now, command, reply, sizeof(reply));
}
static const char *owner = "+12025550123";
static const char *visitor = "+12025550124";
static void provision(tracker_t *t)
{
    sms(t, owner, 1, "OWNER SET +12025550123 PIN 87654321");
    assert(strstr(reply, "OK SAVED"));
}
static void timing_test(void)
{
    tracker_t t=fresh();saves=0;
    sms(&t,owner,1,"SET PIN 24681357 OWNER +12025550123");
    sms(&t,owner,2,"GET TIMING");
    assert(!strcmp(reply,"OK ext_record=30 ext_moving_record=10 ext_send=600 bat_record=300 bat_send_every=4 low_record=900 low_send_every=4 low_battery=50 bat_moving_record=60"));
    sms(&t,owner,3,"SET EXT_RECORD 30 EXT_MOVING_RECORD 5 EXT_SEND 120 BAT_RECORD 60 BAT_SEND_EVERY 2 LOW_RECORD 300 LOW_SEND_EVERY 1 LOW_BATTERY 40");
    assert(saves==2 && t.config.timing.ext_moving_record==5 && t.config.timing.low_battery==40 && t.config.timing.bat_send_every==2);
    assert(t.config.timing.bat_moving_record==60);
    sms(&t,owner,4,"SET BAT_MOVING_RECORD 120");
    assert(t.config.timing.bat_moving_record==120);
    sms(&t,owner,5,"GET TIMING");assert(strstr(reply,"bat_moving_record=120"));assert(strstr(reply,"bat_record=60") && strstr(reply,"low_battery=40"));
}

static void batch_test(void)
{
    tracker_t t=fresh();saves=0;
    sms(&t,owner,1,"SET PIN 24681357 BT ON RECORD_INTERVAL 20 OWNER +12025550123 SEND_INTERVAL 90");
    assert(saves==1 && t.config.revision==1 && t.config.record_seconds==20 && t.config.send_seconds==90);
    assert(!strcmp(t.config.phones[0],owner) && strstr(reply,"Параметров: 5"));
    tracker_config_t before=t.config;
    const char *invalid[]={
        "SET RECORD_INTERVAL 30 SEND_INTERVAL 0",
        "SET RECORD_INTERVAL 30 WHAT 1",
        "SET RECORD_INTERVAL 30 record_interval 40",
        "SET RECORD_INTERVAL 30 BT",
        "SET EXT_SEND 29",
        "SET BAT_SEND_EVERY 97",
        "SET LOW_BATTERY 0",
        "SET BAT_RECORD 600 BAT_MOVING_RECORD 59",
        "SET PHONE2 +12025550123",
        "SET PHONE2 +12025550124 PHONE3 +12025550124",
        "SET"
    };
    for(unsigned i=0;i<sizeof(invalid)/sizeof(invalid[0]);i++) {
        sms(&t,owner,2,invalid[i]);assert(!memcmp(&t.config,&before,sizeof(before)) && saves==1);
        assert(strstr(reply,"Ничего не изменено"));
    }
    strcpy(t.guests[0].phone,visitor);t.guests[0].expires=100;
    fail_save=true;
    sms(&t,owner,3,"SET PIN 87654321 RECORD_INTERVAL 30");
    assert(saves==2 && !memcmp(&t.config,&before,sizeof(before)) && t.guests[0].expires==100);
    fail_save=false;
    sms(&t,owner,4,"set pin 87654321 apn TestAPN apn_user UserName apn_pass SeCrEt roaming on phone2 +12025550124");
    assert(saves==3 && t.config.revision==2 && !t.guests[0].phone[0]);
    assert(!strcmp(t.config.apn,"TestAPN") && !strcmp(t.config.apn_pass,"SeCrEt") && t.config.roaming);
    assert(!strstr(reply,"SeCrEt") && !strstr(reply,"87654321"));
    sms(&t,visitor,5,"SET BT OFF SEND_INTERVAL 20");assert(strstr(reply,"FORBIDDEN") && saves==3);
    sms(&t,owner,6,"SET PHONE2 - APN_PASS - BT OFF");assert(saves==4 && !t.config.bluetooth && !t.config.phones[1][0] && !t.config.apn_pass[0]);
    before=t.config;
    fail_save=true;
    sms(&t,owner,7,"SET OWNER +12025550124");
    assert(!memcmp(&t.config,&before,sizeof(before)));
    fail_save=false;
    sms(&t,owner,8,"SET BT ON PHONE2 +12025550124");
    memcpy(&before,&t.config,sizeof(before));
    strcpy(t.guests[0].phone,"+48777777777");t.guests[0].expires=100;
    sms(&t,owner,9,"SET OWNER +12025550124");
    assert(!strcmp(t.config.phones[0],visitor) && !t.config.phones[1][0]);
    assert(!memcmp(t.config.pin_hash,before.pin_hash,32) && !memcmp(t.config.ble_key,before.ble_key,32));
    assert(!t.guests[0].phone[0]);
    unsigned after_transfer=saves;
    sms(&t,owner,10,"SET SEND_INTERVAL 40");assert(saves==after_transfer && strstr(reply,"AUTH required"));
    sms(&t,visitor,11,"SET SEND_INTERVAL 40");assert(t.config.send_seconds==40);
    tracker_command(&t,(tracker_origin_t){CHANNEL_BLE,NULL,true},12,"SET OWNER +12025550123",reply,sizeof(reply));
    assert(strstr(reply,"OK SAVED") && !strcmp(t.config.phones[0],owner));
    sms(&t,owner,13,"GET CONFIG");assert(strstr(reply,"owner_set=1 pin_set=1"));
    t=fresh();saves=0;
    sms(&t,owner,1,"SET PIN 24681357");assert(!saves && !t.config.phones[0][0]);
    sms(&t,owner,1,"SET OWNER +12025550123");assert(!saves && !t.config.phones[0][0]);
    sms(&t,owner,1,"SET PHONE2 +12025550124");assert(!saves);
    sms(&t,owner,1,"SET SEND_INTERVAL 15");assert(saves==1 && t.config.send_seconds==15);
}
int main(void)
{
    tracker_t t = fresh();
    assert(t.config.bluetooth && tracker_config_valid(&t.config));
    sms(&t, visitor, 0, "SET RECORD_INTERVAL 20");
    assert(t.config.record_seconds == 20);
    tracker_command(&t, (tracker_origin_t){CHANNEL_SERVER, NULL, false}, 0, "STATUS", reply, sizeof(reply));
    assert(strstr(reply, "UNAUTHORIZED"));
    sms(&t, visitor, 0, "status"); assert(strstr(reply,"Владелец: не задан"));
    sms(&t, visitor, 0, "StAtUs"); assert(strstr(reply,"Владелец: не задан"));
    fail_save = true;
    sms(&t, owner, 0, "OWNER SET +12025550123 PIN 87654321");
    assert(strstr(reply, "STORAGE") && !t.config.phones[0][0]);
    fail_save = false;
    provision(&t);
    assert(!strcmp(persisted.phones[0], owner));
    sms(&t, visitor, 2, "advertisement"); assert(!reply[0]);
    sms(&t, visitor, 2, "STATUS"); assert(strstr(reply, "AUTH required"));
    sms(&t, visitor, 3, "STATUS"); assert(!reply[0]);
    sms(&t, visitor, 3, "AUTH 00000000"); assert(!reply[0]);
    sms(&t, visitor, 4, "AUTH 87654321"); assert(strstr(reply, "OK AUTH"));
    sms(&t, visitor, 5, "STATUS"); assert(strstr(reply, "Владелец: задан"));
    sms(&t, visitor, 6, "PHONE ADD +48777777777"); assert(strstr(reply, "FORBIDDEN"));
    sms(&t, visitor, 7, "SET SERVER https://evil.example"); assert(strstr(reply, "FORBIDDEN"));
    sms(&t, visitor, 1804, "STATUS"); assert(strstr(reply, "AUTH required"));
    sms(&t, owner, 1805, "PHONE ADD +48777777777"); assert(strstr(reply, "OK SAVED"));
    sms(&t, "+48777777777", 1806, "STATUS"); assert(strstr(reply, "Владелец: задан"));
    sms(&t, owner, 1807, "PHONE DEL +12025550123"); assert(strstr(reply, "INVALID"));
    assert(!strcmp(t.config.phones[0], owner));
    sms(&t, owner, 1808, "SET SEND_INTERVAL -1"); assert(strstr(reply, "неверное значение"));
    sms(&t, owner, 1808, "SET SERVER http://example.com"); assert(strstr(reply, "неверное значение"));
    uint32_t revision = t.config.revision;
    fail_save = true;
    sms(&t, owner, 1809, "BT OFF"); assert(strstr(reply, "STORAGE"));
    assert(t.config.bluetooth && t.config.revision == revision);
    fail_save = false;
    tracker_t rebooted = fresh(); rebooted.config = persisted;
    sms(&rebooted, visitor, 1, "STATUS"); assert(strstr(reply, "AUTH required"));
    for (unsigned i = 0; i < 5; ++i) sms(&rebooted, visitor, 2+i, "AUTH 00000000");
    sms(&rebooted, visitor, 7, "AUTH 87654321"); assert(!reply[0]);
    sms(&rebooted, owner, 7, "STATUS"); assert(strstr(reply, "Владелец: задан"));
    sms(&rebooted, visitor, 1806, "AUTH 87654321"); assert(strstr(reply, "OK AUTH"));
    sms(&rebooted, owner, 1807, "PIN SET 24681357"); assert(strstr(reply, "OK SAVED"));
    sms(&rebooted, visitor, 1808, "LOC"); assert(strstr(reply, "AUTH required"));
    sms(&rebooted, visitor, 1808, "STATUS"); assert(!reply[0]);
    tracker_command(&rebooted, (tracker_origin_t){CHANNEL_BLE, NULL, false}, 1809, "STATUS", reply, sizeof(reply));
    assert(strstr(reply, "UNAUTHORIZED"));
    sms(&rebooted, owner, 1810, "LOC"); assert(strstr(reply, "Координаты пока не получены"));
    rebooted.fix_valid=true;rebooted.fix_at=1800;rebooted.latitude=52;rebooted.longitude=21;strcpy(rebooted.utc,"20261202120000.000");
    sms(&rebooted, owner, 1810, "LOC");
    assert(strstr(reply,"широта 52.000000, долгота 21.000000") && strstr(reply,"Возраст: 10 с"));
    assert(strstr(reply,"https://maps.google.com/?q=52.000000,21.000000"));
    sms(&rebooted, owner, 1799, "LOC"); assert(strstr(reply,"Возраст: неизвестен"));
    rebooted.sim_ready=true;rebooted.registered=true;rebooted.flash_ready=true;
    sms(&rebooted,owner,1810,"status");
    assert(strstr(reply,"SIM: готова") && strstr(reply,"Сеть: подключена"));
    assert(strstr(reply,"Запись: встроенная память") && strstr(reply,"GPS: 10 с назад"));
    assert(strstr(reply,"https://maps.google.com/?q=52.000000,21.000000"));
    tracker_command(&rebooted,(tracker_origin_t){CHANNEL_BLE,NULL,true},1810,"STATUS",reply,sizeof(reply));
    assert(strstr(reply,"OK setup=0") && !strstr(reply,"Трекер"));
    assert(strstr(reply,"fix=1"));
    tracker_command(&rebooted,(tracker_origin_t){CHANNEL_BLE,NULL,true},1920,"STATUS",reply,sizeof(reply));
    assert(strstr(reply,"fix=0"));
    tracker_command(&rebooted,(tracker_origin_t){CHANNEL_BLE,NULL,true},1920,"LOC",reply,sizeof(reply));
    assert(strstr(reply,"age=120"));
    sms(&rebooted, visitor, 1810, "AUTH 24681357");
    sms(&rebooted, visitor, 1810, "GET BLEKEY"); assert(strstr(reply,"FORBIDDEN"));
    sms(&rebooted, owner, 1810, "SET APN_USER internet"); assert(strstr(reply,"Настройки сохранены"));
    sms(&rebooted, owner, 1810, "SET APN_PASS internet"); assert(strstr(reply,"Настройки сохранены"));
    sms(&rebooted, owner, 1810, "GET CONFIG"); assert(!strstr(reply,"internet"));
    sms(&rebooted, owner, 1810, "SET APN_PASS -"); assert(!rebooted.config.apn_pass[0]);
    sms(&rebooted, owner, 1811, "CAN SEND 123"); assert(strstr(reply, "INVALID"));
    tracker_config_t corrupt = rebooted.config;
    memset(corrupt.phones[0], '1', sizeof(corrupt.phones[0]));
    assert(!tracker_config_valid(&corrupt));
    tracker_t defaults=fresh();
    assert(defaults.config.roaming==1);
    sms(&defaults,owner,1,"SET ROAMING OFF");
    assert(defaults.config.roaming==0 && persisted.roaming==0 && tracker_config_valid(&persisted));
    tracker_t restored={.config=persisted,.save=save_config,.hash=hash_pin};
    assert(restored.config.roaming==0);
    batch_test();
    timing_test();
    puts("PASS: commissioning, persistence failure, guest expiry/blocking/reboot, roles, PIN revocation, strict validation");
}
