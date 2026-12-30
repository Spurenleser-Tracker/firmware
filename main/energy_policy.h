#pragma once
#include "power_policy.h"

typedef struct {
    bool guard;
    bool home;
    int32_t latitude_e6;
    int32_t longitude_e6;
    uint32_t live_seconds;
} energy_plan_t;

void energy_reset(void);
void energy_sleep(uint64_t delay_us);
void energy_sync(const energy_plan_t *plan);
void energy_position(bool valid,bool stationary,double latitude,double longitude,double speed_kmh);
power_timing_t energy_timing(power_timing_t manual,power_source_t source,int percent,bool moving);
const char *energy_mode(void);
bool energy_enabled(void);
bool energy_reserve(void);
unsigned energy_probe_seconds(void);
