#include "power_policy.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    assert(battery_percent(0)==-1 && battery_percent(4400)==-1);
    assert(battery_percent(3300)==0 && battery_percent(4200)==100);
    assert(battery_percent(3849)==59 && battery_percent(3850)==60);
    for(int mv=2501;mv<=4350;mv++)assert(battery_percent(mv)>=battery_percent(mv-1));
    assert(battery_interval(-1)==900 && battery_interval(0)==900 && battery_interval(49)==900);
    assert(battery_interval(50)==300 && battery_interval(100)==300);
    assert(cycle_sleep_us(300,120000000)==180000000);
    assert(cycle_sleep_us(900,120000000)==780000000);
    assert(cycle_sleep_us(300,300000000)==1000000 && cycle_sleep_us(300,400000000)==1000000);
    for(int mv=0;mv<1000;mv++) {
        power_reading_t reading=power_reading(true,mv);
        assert(reading.measurement_valid && reading.millivolts==mv && reading.percent==-1);
        assert(reading.source==POWER_SOURCE_EXTERNAL);
        assert(power_interval(reading.source,reading.percent)==30);
        assert(!power_should_sleep(reading.source));
    }
    for(int mv=2500;mv<=4350;mv++) {
        power_reading_t reading=power_reading(true,mv);
        assert(reading.measurement_valid && reading.source==POWER_SOURCE_BATTERY);
        assert(reading.percent==battery_percent(mv));
        assert(power_interval(reading.source,reading.percent)==(mv>=3800?300:900));
        assert(power_should_sleep(reading.source));
    }
    const int unknown[]={-1,1000,2499,4351,5000};
    for(unsigned i=0;i<sizeof(unknown)/sizeof(unknown[0]);i++) {
        power_reading_t reading=power_reading(true,unknown[i]);
        assert(reading.measurement_valid && reading.source==POWER_SOURCE_UNKNOWN && reading.percent==-1);
        assert(power_interval(reading.source,100)==900);
        assert(power_should_sleep(reading.source));
    }
    for(int mv=0;mv<=5000;mv++) {
        power_reading_t reading=power_reading(false,mv);
        assert(!reading.measurement_valid && reading.source==POWER_SOURCE_UNKNOWN);
        assert(reading.percent==-1 && reading.millivolts==0);
        assert(power_interval(reading.source,reading.percent)==900 && power_should_sleep(reading.source));
    }
    assert(power_cycle_action(POWER_SOURCE_EXTERNAL,false,false,29999999,-1)==POWER_CYCLE_WAIT);
    assert(power_cycle_action(POWER_SOURCE_EXTERNAL,false,false,30000000,-1)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_EXTERNAL,false,false,240000000,-1)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,false,false,10000000,60)==POWER_CYCLE_SLEEP);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,false,false,300000000,60)==POWER_CYCLE_SLEEP);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,false,true,299999999,60)==POWER_CYCLE_WAIT);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,false,true,300000000,60)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_UNKNOWN,false,false,0,-1)==POWER_CYCLE_SLEEP);
    assert(power_cycle_action(POWER_SOURCE_UNKNOWN,false,true,899999999,-1)==POWER_CYCLE_WAIT);
    assert(power_cycle_action(POWER_SOURCE_UNKNOWN,false,true,900000000,-1)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_EXTERNAL,true,false,120000000,-1)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,true,false,299999999,60)==POWER_CYCLE_WAIT);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,true,false,300000000,60)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,true,false,900000000,49)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_UNKNOWN,true,false,900000000,-1)==POWER_CYCLE_MEASURE);
    assert(cycle_sleep_us(120,40000000)==80000000);
    for(int percent=-1;percent<=101;percent++) {
        bool charged=percent>=50 && percent<=100;
        assert(!power_motion_enabled(POWER_SOURCE_BATTERY,percent));
        assert(power_record_interval(POWER_SOURCE_BATTERY,percent,true)==(charged?300:900));
        assert(power_send_interval(POWER_SOURCE_BATTERY,percent,true)==(charged?1200:3600));
        assert(power_send_every(POWER_SOURCE_BATTERY,percent)==4 && power_send_every(POWER_SOURCE_EXTERNAL,percent)==0);
        assert(power_record_interval(POWER_SOURCE_BATTERY,percent,false)==(charged?300:900));
        assert(power_send_interval(POWER_SOURCE_BATTERY,percent,false)==(charged?1200:3600));
        assert(power_motion_enabled(POWER_SOURCE_EXTERNAL,percent));
        assert(power_record_interval(POWER_SOURCE_EXTERNAL,percent,true)==10);
        assert(power_record_interval(POWER_SOURCE_EXTERNAL,percent,false)==30);
        assert(power_send_interval(POWER_SOURCE_EXTERNAL,percent,false)==600);
        assert(power_send_interval(POWER_SOURCE_EXTERNAL,percent,true)==600);
        assert(!power_motion_enabled(POWER_SOURCE_UNKNOWN,percent));
        assert(power_record_interval(POWER_SOURCE_UNKNOWN,percent,true)==900);
    }
    power_timing_t debug={30,5,120,60,2,300,1,40};
    assert(power_timing_valid(&debug));
    power_set_timing(&debug);
    assert(power_interval(POWER_SOURCE_BATTERY,40)==60 && power_interval(POWER_SOURCE_BATTERY,39)==300);
    assert(power_send_every(POWER_SOURCE_BATTERY,40)==2 && power_send_every(POWER_SOURCE_BATTERY,39)==1);
    assert(power_record_interval(POWER_SOURCE_EXTERNAL,-1,true)==5 && power_send_interval(POWER_SOURCE_EXTERNAL,-1,false)==120);
    assert(power_interval(POWER_SOURCE_UNKNOWN,-1)==300);
    power_timing_t invalid=debug;invalid.ext_moving_record=1;
    assert(!power_timing_valid(&invalid));power_set_timing(&invalid);
    assert(power_timing()->ext_moving_record==5);
    invalid=debug;invalid.bat_send_every=0;assert(!power_timing_valid(&invalid));
    invalid=debug;invalid.low_battery=100;assert(!power_timing_valid(&invalid));
    assert(!power_live_tracking(POWER_SOURCE_EXTERNAL));
    power_timing_t live={5,2,30,60,2,300,1,50};
    power_set_timing(&live);
    assert(power_live_tracking(POWER_SOURCE_EXTERNAL));
    assert(!power_live_tracking(POWER_SOURCE_BATTERY) && !power_live_tracking(POWER_SOURCE_UNKNOWN));
    assert(power_record_interval(POWER_SOURCE_EXTERNAL,-1,false)==1);
    assert(power_record_interval(POWER_SOURCE_EXTERNAL,-1,true)==1);
    assert(power_send_interval(POWER_SOURCE_BATTERY,80,true)==120);
    assert(power_send_interval(POWER_SOURCE_BATTERY,20,false)==300);
    assert(!live_upload_due(3,29999999));
    assert(live_upload_due(4,3000000));
    assert(live_upload_due(0,30000000));
    live.ext_send=31;power_set_timing(&live);
    assert(!power_live_tracking(POWER_SOURCE_EXTERNAL));
    puts("PASS: battery curve, source classification, external no-sleep policy, ADC failure and cycle deadlines");
}
