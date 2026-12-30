#include "tracker.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static bool phone_valid(const char *phone)
{
    if (!phone || phone[0] != '+') return false;
    size_t n = strlen(phone);
    if (n < 8 || n >= TRACKER_PHONE_SIZE) return false;
    for (size_t i = 1; i < n; ++i) if (!isdigit((unsigned char)phone[i])) return false;
    return phone[1] != '0';
}

static bool pin_valid(const char *pin)
{
    if (!pin || strlen(pin) < 6 || strlen(pin) > 8) return false;
    for (; *pin; ++pin) if (!isdigit((unsigned char)*pin)) return false;
    return true;
}

static bool parse_key(const char *text, uint8_t key[32])
{
    if (strlen(text) != 64) return false;
    unsigned any = 0;
    for (unsigned i = 0; i < 32; ++i) {
        char pair[3] = {text[2*i], text[2*i+1], 0};
        if (!isxdigit((unsigned char)pair[0]) || !isxdigit((unsigned char)pair[1])) return false;
        key[i] = (uint8_t)strtoul(pair, NULL, 16); any |= key[i];
    }
    return any != 0;
}

void tracker_defaults(tracker_config_t *c)
{
    memset(c, 0, sizeof(*c));
    c->version = TRACKER_VERSION;
    c->record_seconds = 10;
    c->send_seconds = 60;
    c->bluetooth = 1;
    c->roaming = 1;
    c->timing = (power_timing_t)POWER_TIMING_DEFAULTS;
}

void tracker_config_upgrade(const tracker_config_v3_t *old, tracker_config_t *c)
{
    memset(c, 0, sizeof(*c));
    memcpy(c, old, sizeof(*old));
    c->version = TRACKER_VERSION;
    c->timing = (power_timing_t)POWER_TIMING_DEFAULTS;
}

void tracker_config_upgrade_v4(tracker_config_t *config)
{
    config->version = TRACKER_VERSION;
    config->timing.bat_moving_record = ((power_timing_t)POWER_TIMING_DEFAULTS).bat_moving_record;
    // The server needs a fresh snapshot even when the previous revision was acknowledged.
    if (config->revision < UINT32_MAX) ++config->revision;
}

bool tracker_config_valid(const tracker_config_t *c)
{
    if (c->version != TRACKER_VERSION || c->bluetooth > 1 || c->roaming > 1 ||
        c->record_seconds < 1 || c->record_seconds > 86400 ||
        c->send_seconds < 1 || c->send_seconds > 86400 ||
        !memchr(c->apn_user, 0, sizeof(c->apn_user)) || !memchr(c->apn_pass, 0, sizeof(c->apn_pass)) ||
        !memchr(c->apn, 0, sizeof(c->apn)) || !memchr(c->server, 0, sizeof(c->server)) ||
        !power_timing_valid(&c->timing)) return false;
    if (c->server[0] && strncmp(c->server, "https://", 8)) return false;
    for (size_t i = 0; i < TRACKER_PHONES; ++i) {
        if (!memchr(c->phones[i], 0, TRACKER_PHONE_SIZE)) return false;
        if (c->phones[i][0] && (!phone_valid(c->phones[i]) || !c->phones[0][0])) return false;
    }
    return true;
}

static bool commit(tracker_t *t, tracker_config_t *next)
{
    if (next->revision == UINT32_MAX) return false;
    ++next->revision;
    if (!tracker_config_valid(next) || !t->save || !t->save(next)) return false;
    t->config = *next;
    return true;
}

static tracker_guest_t *guest(tracker_t *t, const char *phone, uint64_t now)
{
    tracker_guest_t *empty = NULL;
    for (size_t i = 0; i < TRACKER_GUESTS; ++i) {
        tracker_guest_t *g = &t->guests[i];
        if (!strcmp(g->phone, phone)) return g;
        if (!g->phone[0] || (now >= g->expires && now >= g->blocked_until && now >= g->prompt_after)) empty = g;
    }
    if (!empty) return NULL;
    memset(empty, 0, sizeof(*empty));
    snprintf(empty->phone, sizeof(empty->phone), "%s", phone);
    return empty;
}

static bool number(const char *s, uint32_t *value)
{
    if (!s || !*s) return false;
    for (const char *p = s; *p; ++p) if (!isdigit((unsigned char)*p)) return false;
    char *end;
    unsigned long n = strtoul(s, &end, 10);
    if (*end || n < 1 || n > 86400) return false;
    *value = (uint32_t)n;
    return true;
}

static void set_error(tracker_origin_t o,char *reply,size_t cap,const char *code,const char *parameter)
{
    if(o.channel==CHANNEL_SMS) {
        const char *reason="ошибка сохранения";
        if(!strcmp(code,"PAIRS_REQUIRED")) reason="нужны пары параметр значение";
        else if(!strcmp(code,"UNKNOWN_PARAMETER")) reason="неизвестный параметр";
        else if(!strcmp(code,"DUPLICATE_PARAMETER")) reason="параметр повторён";
        else if(!strcmp(code,"INVALID_VALUE")) reason="неверное значение";
        else if(!strcmp(code,"OWNER_ALREADY_SET")) reason="владелец уже задан";
        else if(!strcmp(code,"OWNER_AND_PIN_REQUIRED")) reason="задайте владельца и PIN вместе";
        else if(!strcmp(code,"OWNER_REQUIRED")) reason="сначала задайте владельца";
        else if(!strcmp(code,"DUPLICATE_PHONE")) reason="номер уже есть в списке";
        snprintf(reply,cap,"%s: %s. Ничего не изменено.",parameter,reason);
    } else snprintf(reply,cap,"ERR %s %s",code,parameter);
}

static void set_batch(tracker_t *t,tracker_origin_t o,char **args,unsigned n,char *reply,size_t cap)
{
    static const char *names[]={"OWNER","PIN","BT","BLE_KEY","RECORD_INTERVAL","SEND_INTERVAL",
        "APN","APN_USER","APN_PASS","SERVER","ROAMING","PHONE2","PHONE3","PHONE4","PHONE5",
        "EXT_RECORD","EXT_MOVING_RECORD","EXT_SEND","BAT_RECORD","BAT_SEND_EVERY","LOW_RECORD","LOW_SEND_EVERY","LOW_BATTERY","BAT_MOVING_RECORD"};
    if(n<3 || !(n&1)) {set_error(o,reply,cap,"PAIRS_REQUIRED","SET параметр значение");return;}
    tracker_config_t next=t->config;
    bool setup=!next.phones[0][0];
    uint32_t seen=0;
    const char *pin=NULL;
    for(unsigned i=1;i<n;i+=2) {
        unsigned field;
        for(field=0;field<sizeof(names)/sizeof(names[0]);field++) if(!strcasecmp(args[i],names[field])) break;
        if(field==sizeof(names)/sizeof(names[0])) {set_error(o,reply,cap,"UNKNOWN_PARAMETER",args[i]);return;}
        if(seen&(1U<<field)) {set_error(o,reply,cap,"DUPLICATE_PARAMETER",names[field]);return;}
        seen|=1U<<field;
        const char *value=args[i+1];bool valid=false;
        switch(field) {
        case 0:
            valid=phone_valid(value);
            if(valid) strcpy(next.phones[0],value);
            break;
        case 1: valid=pin_valid(value);pin=value;break;
        case 2: case 10:
            valid=!strcasecmp(value,"ON") || !strcasecmp(value,"OFF");
            if(valid) {if(field==2) next.bluetooth=!strcasecmp(value,"ON");else next.roaming=!strcasecmp(value,"ON");}
            break;
        case 3: valid=parse_key(value,next.ble_key);break;
        case 4: if(t->automatic_power){set_error(o,reply,cap,"AUTOMATIC_POWER_POLICY",names[field]);return;}
            valid=number(value,&next.record_seconds);break;
        case 5: if(t->automatic_power){set_error(o,reply,cap,"AUTOMATIC_POWER_POLICY",names[field]);return;}
            valid=number(value,&next.send_seconds);break;
        case 6: valid=strlen(value)<sizeof(next.apn);if(valid) strcpy(next.apn,value);break;
        case 7: case 8:
            valid=strlen(value)<sizeof(next.apn_user);
            if(valid) strcpy(field==7?next.apn_user:next.apn_pass,!strcmp(value,"-")?"":value);
            break;
        case 9:
            valid=strlen(value)<sizeof(next.server) && strlen(value)>8 && !strncmp(value,"https://",8);
            if(valid) strcpy(next.server,value);
            break;
        case 11: case 12: case 13: case 14:
            valid=!strcmp(value,"-") || phone_valid(value);
            if(valid) strcpy(next.phones[field-10],!strcmp(value,"-")?"":value);
            break;
        default: {
            uint32_t *timing[]={&next.timing.ext_record,&next.timing.ext_moving_record,&next.timing.ext_send,
                &next.timing.bat_record,&next.timing.bat_send_every,&next.timing.low_record,
                &next.timing.low_send_every,&next.timing.low_battery,&next.timing.bat_moving_record};
            valid=number(value,timing[field-15]);
            break;
        }
        }
        if(!valid) {set_error(o,reply,cap,"INVALID_VALUE",names[field]);return;}
    }
    if(!power_timing_valid(&next.timing)) {
        for(unsigned field=15;field<sizeof(names)/sizeof(names[0]);field++) if(seen&(1U<<field)) {
            set_error(o,reply,cap,"INVALID_VALUE",names[field]);return;
        }
    }
    if(setup && (seen&3) && (seen&3)!=3) {
        set_error(o,reply,cap,"OWNER_AND_PIN_REQUIRED","OWNER + PIN");return;
    }
    if(seen&1U) for(unsigned i=1;i<TRACKER_PHONES;i++) {
        if(!(seen&(1U<<(i+10))) && !strcmp(next.phones[i],next.phones[0])) next.phones[i][0]=0;
    }
    for(unsigned i=1;i<TRACKER_PHONES;i++) if(next.phones[i][0]) {
        if(!next.phones[0][0]) {set_error(o,reply,cap,"OWNER_REQUIRED",names[i+10]);return;}
        for(unsigned j=0;j<i;j++) if(!strcmp(next.phones[i],next.phones[j])) {
            set_error(o,reply,cap,"DUPLICATE_PHONE",names[i+10]);return;
        }
    }
    if(pin && (!t->hash || !t->hash(next.salt,pin,next.pin_hash))) {
        set_error(o,reply,cap,"HASH_FAILED","PIN");return;
    }
    if(!commit(t,&next)) {set_error(o,reply,cap,"STORAGE","SET");return;}
    if(seen&((3U)|(15U<<11))) memset(t->guests,0,sizeof(t->guests));
    if(o.channel==CHANNEL_SMS) snprintf(reply,cap,"Настройки сохранены. Параметров: %u.",(n-1)/2);
    else snprintf(reply,cap,"OK SAVED rev=%lu",(unsigned long)t->config.revision);
}

void tracker_command(tracker_t *t, tracker_origin_t o, uint64_t now,
                     const char *input, char *reply, size_t cap)
{
    if (!cap) return;
    reply[0] = 0;
    if (!input || strlen(input) >= TRACKER_COMMAND_SIZE) return;
    char text[TRACKER_COMMAND_SIZE];
    strcpy(text, input);
    char *args[128], *save = NULL;
    unsigned n = 0;
    for (char *p = strtok_r(text, " \t\r\n", &save); p; p = strtok_r(NULL, " \t\r\n", &save)) {
        if (n == 128) return;
        args[n++] = p;
    }
    if (!n) return;
    bool known = !strcasecmp(args[0], "HELP") || !strcasecmp(args[0], "STATUS") ||
        !strcasecmp(args[0], "AUTH") || !strcasecmp(args[0], "LOGOUT") ||
        !strcasecmp(args[0], "OWNER") || !strcasecmp(args[0], "PHONE") ||
        !strcasecmp(args[0], "PIN") || !strcasecmp(args[0], "BT") ||
        !strcasecmp(args[0], "SET") || !strcasecmp(args[0], "GET") ||
        !strcasecmp(args[0], "LOC") || !strcasecmp(args[0], "UPLOAD");
    bool setup = !t->config.phones[0][0];
    bool owner = false, trusted = false;
    tracker_guest_t *g = NULL;
    if (o.channel == CHANNEL_SMS) {
        if (!phone_valid(o.phone)) return;
        for (size_t i = 0; i < TRACKER_PHONES; ++i) {
            if (!strcmp(t->config.phones[i], o.phone)) {
                trusted = true;
                owner = i == 0;
            }
        }
        if (!setup && !trusted) {
            if (!known) return;
            g = guest(t, o.phone, now);
            if (!g || now < g->blocked_until) return;
            if (!strcasecmp(args[0], "AUTH") && n == 2) {
                if (now >= t->auth_window) { t->auth_window = now + 1800; t->auth_attempts = 0; }
                if (t->auth_attempts >= 20) return;
                ++t->auth_attempts;
                uint8_t hash[32] = {0};
                unsigned difference = 0;
                bool valid = pin_valid(args[1]) && t->hash && t->hash(t->config.salt, args[1], hash);
                for (size_t i = 0; i < sizeof(hash); ++i) difference |= hash[i] ^ t->config.pin_hash[i];
                if (valid && !difference) {
                    g->expires = now + 1800;
                    g->failures = 0;
                    snprintf(reply, cap, "OK AUTH 1800s; resend command");
                } else if (++g->failures >= 5) {
                    g->blocked_until = now + 1800;
                    g->expires = 0;
                    g->failures = 0;
                }
                return;
            }
            if (now >= g->expires) {
                if (now >= g->prompt_after) {
                    g->prompt_after = now + 1800;
                    snprintf(reply, cap, "AUTH required: AUTH <PIN>");
                }
                return;
            }
        }
    } else {
        if (o.channel == CHANNEL_BLE && !t->config.bluetooth) return;
        owner = o.owner_authenticated;
        if ((!setup || o.channel == CHANNEL_SERVER) && !owner) {
            snprintf(reply, cap, "ERR UNAUTHORIZED");
            return;
        }
    }
    bool admin = owner || (setup && o.channel != CHANNEL_SERVER);
    if (!strcasecmp(args[0], "HELP") && n == 1) {
        snprintf(reply, cap, "STATUS LOC AUTH LOGOUT GET CONFIG BT ON/OFF SET OWNER PHONE PIN UPLOAD NOW");
        return;
    }
    if (!strcasecmp(args[0], "STATUS") && n == 1) {
        if(o.channel==CHANNEL_SMS) {
            char position[160];
            if(t->fix_valid) snprintf(position,sizeof(position),
                "GPS: %llu с назад\nhttps://maps.google.com/?q=%.6f,%.6f",
                (unsigned long long)(now>=t->fix_at?now-t->fix_at:0),t->latitude,t->longitude);
            else snprintf(position,sizeof(position),"GPS: координат пока нет");
            char battery[96]="";
            if(t->automatic_power) {
                if(t->external_power)snprintf(battery,sizeof(battery),"\nПитание: внешнее");
                else if(t->battery_percent>=0)snprintf(battery,sizeof(battery),"\nБатарея: %d мВ, ~%d%%",t->battery_mv,t->battery_percent);
                else snprintf(battery,sizeof(battery),"\nБатарея: нет замера");
            }
            snprintf(reply,cap,"Трекер работает\nSIM: %s\nСеть: %s\nBluetooth: %s\nЗапись: %s\nВладелец: %s\n%s%s",
                t->sim_ready?"готова":"не готова",t->registered?"подключена":"нет регистрации",
                t->config.bluetooth?"вкл":"выкл",t->sd_ready?"microSD":t->flash_ready?"встроенная память":"недоступна",
                setup?"не задан":"задан",position,battery);
            return;
        }
        snprintf(reply, cap, "OK setup=%u rev=%lu bt=%u sim=%u sms=%u net=%u sd=%u flash=%u fix=%u",
                 setup, (unsigned long)t->config.revision, t->config.bluetooth,
                 t->sim_ready, t->sms_ready, t->registered, t->sd_ready, t->flash_ready,
                 t->fix_valid && now>=t->fix_at && now-t->fix_at<120);
        if(t->automatic_power)snprintf(reply+strlen(reply),cap>strlen(reply)?cap-strlen(reply):0,
            " battery_mv=%d battery_percent=%d cycle=%u power=auto external_power=%u",t->battery_mv,t->battery_percent,t->cycle_seconds,t->external_power);
        return;
    }
    if (!strcasecmp(args[0], "LOGOUT") && n == 1) {
        if (g) g->expires = 0;
        snprintf(reply, cap, "OK LOGOUT");
        return;
    }
    if (!strcasecmp(args[0], "LOC") && n == 1) {
        if(o.channel==CHANNEL_SMS) {
            if(!t->fix_valid) snprintf(reply,cap,"Координаты пока не получены. Попробуйте позже.");
            else if(now>=t->fix_at) snprintf(reply,cap,"Последняя позиция: широта %.6f, долгота %.6f\nВозраст: %llu с\nhttps://maps.google.com/?q=%.6f,%.6f",
                t->latitude,t->longitude,(unsigned long long)(now-t->fix_at),t->latitude,t->longitude);
            else snprintf(reply,cap,"Последняя позиция: широта %.6f, долгота %.6f\nВозраст: неизвестен\nhttps://maps.google.com/?q=%.6f,%.6f",
                t->latitude,t->longitude,t->latitude,t->longitude);
            return;
        }
        if (!t->fix_valid) snprintf(reply, cap, "ERR NO_FIX");
        else snprintf(reply, cap, "OK lat=%.6f lon=%.6f age=%llu utc=%s https://maps.google.com/?q=%.6f,%.6f",
                      t->latitude, t->longitude, (unsigned long long)(now - t->fix_at), t->utc,
                      t->latitude, t->longitude);
        return;
    }
    if (!strcasecmp(args[0], "UPLOAD") && n == 2 && !strcasecmp(args[1], "NOW")) {
        snprintf(reply, cap, "ERR NOT_IMPLEMENTED");
        return;
    }
    if (!strcasecmp(args[0], "GET") && n == 2 && !strcasecmp(args[1], "CONFIG")) {
        snprintf(reply, cap, "OK rev=%lu record=%lu send=%lu bt=%u roaming=%u owner_set=%u pin_set=%u",
                 (unsigned long)t->config.revision, (unsigned long)(t->automatic_power?t->cycle_seconds:t->config.record_seconds),
                 (unsigned long)(t->automatic_power?t->send_cycle_seconds:t->config.send_seconds), t->config.bluetooth, t->config.roaming,
                 !!t->config.phones[0][0], !!t->config.phones[0][0]);
        if(t->automatic_power)snprintf(reply+strlen(reply),cap>strlen(reply)?cap-strlen(reply):0,
            " power=auto battery_mv=%d battery_percent=%d cycle=%u external_power=%u",t->battery_mv,t->battery_percent,t->cycle_seconds,t->external_power);
        return;
    }
    if (!strcasecmp(args[0], "GET") && n == 2 && !strcasecmp(args[1], "TIMING")) {
        const power_timing_t *g = &t->config.timing;
        snprintf(reply, cap, "OK ext_record=%lu ext_moving_record=%lu ext_send=%lu bat_record=%lu bat_send_every=%lu "
                 "low_record=%lu low_send_every=%lu low_battery=%lu bat_moving_record=%lu",
                 (unsigned long)g->ext_record, (unsigned long)g->ext_moving_record, (unsigned long)g->ext_send,
                 (unsigned long)g->bat_record, (unsigned long)g->bat_send_every, (unsigned long)g->low_record,
                 (unsigned long)g->low_send_every, (unsigned long)g->low_battery, (unsigned long)g->bat_moving_record);
        return;
    }
    if (!admin) { snprintf(reply, cap, "ERR FORBIDDEN"); return; }
    if (!strcasecmp(args[0], "GET") && n == 2 && !strcasecmp(args[1], "BLEKEY") && !setup) {
        char encoded[65];
        for (unsigned i=0; i<32; ++i) snprintf(encoded+i*2, 3, "%02x", t->config.ble_key[i]);
        snprintf(reply, cap, "OK ble_key=%s", encoded);
        return;
    }
    if (!strcasecmp(args[0], "GET") && n == 2 && !strcasecmp(args[1], "NETWORK")) {
        snprintf(reply, cap, "OK apn=%s server=%s user=%s pass_set=%u", t->config.apn[0] ? t->config.apn : "-",
                 t->config.server[0] ? t->config.server : "-",
                 t->config.apn_user[0] ? t->config.apn_user : "-", !!t->config.apn_pass[0]);
        return;
    }
    if (!strcasecmp(args[0], "GET") && n == 2 && !strcasecmp(args[1], "PHONES")) {
        snprintf(reply, cap, "OK owner=%s p2=%s p3=%s p4=%s p5=%s", t->config.phones[0][0] ? t->config.phones[0] : "-",
                 t->config.phones[1], t->config.phones[2], t->config.phones[3], t->config.phones[4]);
        return;
    }
    if(!strcasecmp(args[0],"SET")) {set_batch(t,o,args,n,reply,cap);return;}
    tracker_config_t next = t->config;
    bool changed = false, reset_guests = false;
    if (!strcasecmp(args[0], "OWNER") && (n == 5 || n == 7) && !strcasecmp(args[1], "SET") &&
        !strcasecmp(args[3], "PIN") && setup && phone_valid(args[2]) && pin_valid(args[4])) {
        snprintf(next.phones[0], sizeof(next.phones[0]), "%s", args[2]);
        changed = t->hash && t->hash(next.salt, args[4], next.pin_hash);
        if (n == 7) changed = changed && !strcasecmp(args[5], "KEY") && parse_key(args[6], next.ble_key);
        reset_guests = true;
    } else if (!strcasecmp(args[0], "PIN") && n == 3 && !strcasecmp(args[1], "SET") && !setup && pin_valid(args[2])) {
        changed = t->hash && t->hash(next.salt, args[2], next.pin_hash);
        reset_guests = true;
    } else if (!strcasecmp(args[0], "PHONE") && n == 3 && !setup && phone_valid(args[2])) {
        if (!strcasecmp(args[1], "ADD")) {
            bool exists = false;
            for (size_t i = 0; i < TRACKER_PHONES; ++i) exists |= !strcmp(next.phones[i], args[2]);
            if (!exists) for (size_t i = 1; i < TRACKER_PHONES; ++i) if (!next.phones[i][0]) {
                strcpy(next.phones[i], args[2]); changed = true; break;
            }
        } else if (!strcasecmp(args[1], "DEL")) {
            for (size_t i = 1; i < TRACKER_PHONES; ++i) if (!strcmp(next.phones[i], args[2])) {
                next.phones[i][0] = 0; changed = true;
            }
        }
        reset_guests = true;
    } else if (!strcasecmp(args[0], "BT") && n == 2) {
        if (!strcasecmp(args[1], "ON") || !strcasecmp(args[1], "OFF")) {
            next.bluetooth = !strcasecmp(args[1], "ON"); changed = true;
        }
    }
    if (!changed) { snprintf(reply, cap, "ERR INVALID_OR_UNSUPPORTED"); return; }
    if (!commit(t, &next)) { snprintf(reply, cap, "ERR STORAGE"); return; }
    if (reset_guests) memset(t->guests, 0, sizeof(t->guests));
    snprintf(reply, cap, "OK SAVED rev=%lu", (unsigned long)t->config.revision);
}
