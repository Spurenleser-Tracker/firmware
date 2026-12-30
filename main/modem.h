#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include "esp_err.h"
typedef struct { char utc[24]; double latitude; double longitude; double speed_kmh; double hdop; double course; } tracker_fix_t;
typedef void (*sms_command_fn)(const char *phone, const char *command, char *reply, unsigned capacity);
esp_err_t modem_start(void);
bool modem_power_off(void);
bool modem_read_time(time_t *utc);
bool modem_read_fix(tracker_fix_t *fix);
void modem_sms_poll(sms_command_fn handler);
void modem_state(bool *sim, bool *sms, bool *registered);
typedef struct {
    unsigned at_timeouts,at_errors,hangup_failures;
    int last_error_code,signal_rssi;
    char last_timeout[16];
    const char *gnss_state;
#ifdef TRACKER_TCALL
    const char *agps_result;
    unsigned agps_attempts;
#endif
} modem_diagnostics_t;
void modem_diagnostics(modem_diagnostics_t *out);
bool modem_recover(unsigned stage);
#ifdef TRACKER_TCALL
bool modem_silent(void);
bool modem_restart_allowed(void);
#else
void modem_gnss_search_finished(bool found);
#endif

bool modem_store_sms(const char *pdu);

typedef struct {uint64_t budget_until;unsigned sent;int delete_pending;} modem_sleep_state_t;
void modem_save_sleep(modem_sleep_state_t *state,unsigned sleep_seconds);
void modem_resume_sleep(const modem_sleep_state_t *state);
