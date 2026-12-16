#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "tracker.h"
#include "modem.h"
#include "settings_report.h"
void runtime_init(void);
void runtime_quiesce(void);
void runtime_power(bool *external_power,int *battery_percent);
void runtime_battery(int mv,int percent,unsigned seconds,unsigned send_seconds,bool external_power);
tracker_config_t runtime_config(void);
bool runtime_settings_report_poll(void);
void runtime_usb(const char *request,char *reply,unsigned capacity);
void runtime_sms(const char *phone,const char *command,char *reply,unsigned capacity);
void runtime_ble(uint32_t session,const char *command,char *reply,unsigned capacity);
void runtime_fix(const tracker_fix_t *fix);
void runtime_modem_state(bool sim,bool sms,bool registered);
void runtime_storage(bool sd, bool flash);

void runtime_sim_number(const char *number);

void runtime_server(const char *command,char *reply,unsigned capacity);

typedef struct {
    tracker_guest_t guests[TRACKER_GUESTS];
    uint64_t auth_window,block_until;
    unsigned auth_attempts,failures;
} runtime_sleep_state_t;
void runtime_save_sleep(runtime_sleep_state_t *state,unsigned sleep_seconds);
void runtime_resume_sleep(const runtime_sleep_state_t *state);
