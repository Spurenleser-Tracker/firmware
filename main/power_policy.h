#pragma once
#include <stdbool.h>
#include <stdint.h>

// Tracking timing, configurable per device (SET EXT_RECORD ... LOW_BATTERY). The defaults are the
// Balanced profile: battery sends every four base intervals, external power sends every 10 minutes.
typedef struct {
    uint32_t ext_record;
    uint32_t ext_moving_record;
    uint32_t ext_send;
    uint32_t bat_record;
    uint32_t bat_send_every;
    uint32_t low_record;
    uint32_t low_send_every;
    uint32_t low_battery;
    uint32_t bat_moving_record;
} power_timing_t;
#define POWER_TIMING_DEFAULTS {30u, 10u, 600u, 300u, 4u, 900u, 4u, 50u, 60u}

typedef enum {
    POWER_SOURCE_UNKNOWN,
    POWER_SOURCE_BATTERY,
    POWER_SOURCE_EXTERNAL
} power_source_t;

typedef enum {
    POWER_CYCLE_WAIT,
    POWER_CYCLE_MEASURE,
    POWER_CYCLE_SLEEP
} power_cycle_action_t;

typedef struct {
    bool measurement_valid;
    int millivolts;
    int percent;
    power_source_t source;
} power_reading_t;

bool power_timing_valid(const power_timing_t *timing);
void power_set_timing(const power_timing_t *timing);
const power_timing_t *power_timing(void);
power_reading_t power_reading(bool measurement_valid,int millivolts);
unsigned power_interval(power_source_t source,int percent);
bool power_should_sleep(power_source_t source);
power_cycle_action_t power_cycle_action(power_source_t source,bool commissioning,bool grace_active,uint64_t elapsed_us,unsigned interval_seconds);
int battery_percent(int millivolts);
unsigned battery_interval(int percent);
uint32_t battery_upload_elapsed(uint32_t seconds,uint64_t cycle_us);
uint64_t cycle_sleep_us(unsigned interval_seconds, uint64_t elapsed_us);

bool power_live_tracking(power_source_t source);
bool live_upload_due(unsigned recorded,uint64_t elapsed_us);
bool power_motion_enabled(power_source_t source,int percent);
unsigned power_record_interval(power_source_t source,int percent,bool moving);
unsigned power_send_interval(power_source_t source,int percent,bool moving);
// Battery uploads after this many base intervals; 0 on external power, which sends by time.
unsigned power_send_every(power_source_t source,int percent);
