#include "power_policy.h"

static power_timing_t timing=POWER_TIMING_DEFAULTS;

static bool within(uint32_t value,uint32_t low,uint32_t high) {return value>=low && value<=high;}
bool power_timing_valid(const power_timing_t *t)
{
    return t && within(t->ext_record,5,3600) && within(t->ext_moving_record,2,600) && within(t->ext_send,30,86400) &&
        within(t->bat_record,60,86400) && within(t->bat_send_every,1,96) && within(t->low_record,60,86400) &&
        within(t->low_send_every,1,96) && within(t->low_battery,1,99) && within(t->bat_moving_record,60,86400);
}
void power_set_timing(const power_timing_t *t) {if(power_timing_valid(t))timing=*t;}
const power_timing_t *power_timing(void) {return &timing;}

int battery_percent(int mv)
{
    // Approximate rested single-cell Li-ion curve; not a coulomb counter.
    static const int voltage[]={3300,3500,3600,3680,3740,3800,3850,3910,3980,4070,4200};
    if(mv<2500 || mv>4350)return -1;
    if(mv<=voltage[0])return 0;
    for(unsigned i=1;i<sizeof(voltage)/sizeof(voltage[0]);i++)
        if(mv<voltage[i])return (int)(i-1)*10+(mv-voltage[i-1])*10/(voltage[i]-voltage[i-1]);
    return 100;
}
power_reading_t power_reading(bool measurement_valid,int millivolts)
{
    power_reading_t reading={.measurement_valid=measurement_valid,.millivolts=measurement_valid?millivolts:0,
        .percent=-1,.source=POWER_SOURCE_UNKNOWN};
    if(!measurement_valid)return reading;
    // Q7 disconnects the battery divider when VBUS is present on this board.
    if(millivolts>=0 && millivolts<1000)reading.source=POWER_SOURCE_EXTERNAL;
    else if(millivolts>=2500 && millivolts<=4350) {
        reading.source=POWER_SOURCE_BATTERY;
        reading.percent=battery_percent(millivolts);
    }
    return reading;
}
unsigned power_interval(power_source_t source,int percent)
{
    if(source==POWER_SOURCE_EXTERNAL)return timing.ext_record;
    return source==POWER_SOURCE_BATTERY?battery_interval(percent):timing.low_record;
}
bool power_should_sleep(power_source_t source) {return source!=POWER_SOURCE_EXTERNAL;}
power_cycle_action_t power_cycle_action(power_source_t source,bool commissioning,bool grace_active,uint64_t elapsed_us,unsigned interval_seconds)
{
    if(!commissioning && !grace_active && power_should_sleep(source))return POWER_CYCLE_SLEEP;
    if(elapsed_us>=(uint64_t)interval_seconds*1000000)return POWER_CYCLE_MEASURE;
    return POWER_CYCLE_WAIT;
}
static bool charged(int percent) {return percent>=(int)timing.low_battery && percent<=100;}
unsigned battery_interval(int percent) {return charged(percent)?timing.bat_record:timing.low_record;}
uint32_t battery_upload_elapsed(uint32_t seconds,uint64_t cycle_us)
{
    uint64_t total=seconds+cycle_us/1000000;
    return total>UINT32_MAX?UINT32_MAX:(uint32_t)total;
}
uint64_t cycle_sleep_us(unsigned interval_seconds,uint64_t elapsed_us)
{
    uint64_t period=(uint64_t)interval_seconds*1000000;
    return elapsed_us<period?period-elapsed_us:1000000;
}

bool power_live_tracking(power_source_t source)
{
    // SET carries only timings, not the profile name. The three external minima select Live Tracking.
    return source==POWER_SOURCE_EXTERNAL && timing.ext_record==5 && timing.ext_moving_record==2 && timing.ext_send==30;
}
bool live_upload_due(unsigned recorded,uint64_t elapsed_us)
{
    return recorded>=10 || elapsed_us>=30000000;
}

bool power_motion_enabled(power_source_t source,int percent)
{
    // Battery always sleeps between periodic fixes, also while moving, to save charge.
    (void)percent;
    return source==POWER_SOURCE_EXTERNAL;
}
unsigned power_record_interval(power_source_t source,int percent,bool moving)
{
    if(power_live_tracking(source))return 1;
    if(moving && source==POWER_SOURCE_BATTERY && percent>=0 && percent<=100)return timing.bat_moving_record;
    return moving && power_motion_enabled(source,percent)?timing.ext_moving_record:power_interval(source,percent);
}
unsigned power_send_interval(power_source_t source,int percent,bool moving)
{
    (void)moving;
    if(source==POWER_SOURCE_EXTERNAL)return timing.ext_send;
    return power_interval(source,percent)*power_send_every(source,percent);
}
unsigned power_send_every(power_source_t source,int percent)
{
    if(source==POWER_SOURCE_EXTERNAL)return 0;
    return source==POWER_SOURCE_BATTERY && charged(percent)?timing.bat_send_every:timing.low_send_every;
}
