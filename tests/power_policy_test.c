#include "power_policy.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "energy_policy.h"

#define SECOND INT64_C(1000000)
static int64_t uptime;
int64_t esp_timer_get_time(void) {return uptime;}

static const power_timing_t manual_live={5,2,30,60,1,120,1,50,60};

static void expect_energy(power_source_t source,int charge,bool moving,const char *name,unsigned record,unsigned send)
{
    power_timing_t next=energy_timing(manual_live,source,charge,moving);
    assert(power_timing_valid(&next));
    power_set_timing(&next);
    assert(!strcmp(energy_mode(),name));
    assert(power_record_interval(source,charge,moving)==record);
    assert(power_send_interval(source,charge,moving)==send);
    assert(power_live_tracking(source)==(source==POWER_SOURCE_EXTERNAL && record==1));
}

static void adaptive_energy(void)
{
    const power_source_t ext=POWER_SOURCE_EXTERNAL,bat=POWER_SOURCE_BATTERY;
    energy_reset();
    expect_energy(ext,-1,false,"manual",1,30);
    expect_energy(bat,5,true,"manual",60,120);
    energy_plan_t plan={.home=true,.latitude_e6=50000000,.longitude_e6=-3000000};
    energy_sync(&plan);
    expect_energy(ext,-1,false,"parking",60,300);
    assert(energy_probe_seconds()==5);
    expect_energy(bat,80,false,"parking",300,900);
    energy_position(true,true,50,-3,0);
    uptime=1799*SECOND;
    energy_position(true,true,50,-3,0);
    expect_energy(bat,80,false,"parking",300,900);
    energy_sync(&plan);
    uptime+=SECOND;
    energy_position(true,true,50,-3,0);
    expect_energy(ext,-1,false,"home",120,900);
    assert(energy_probe_seconds()==10);
    energy_position(true,true,50.0011,-3,0);
    expect_energy(bat,70,false,"home",900,3600);
    expect_energy(bat,25,false,"home",1800,7200);
    energy_position(true,true,50.0015,-3,0);
    expect_energy(ext,-1,false,"parking",60,300);
    energy_position(true,true,50,-3,0);
    energy_sleep(1800*SECOND);
    uptime=0;
    energy_position(true,true,50,-3,0);
    expect_energy(bat,80,false,"home",900,3600);
    energy_position(false,false,0,0,0);
    expect_energy(bat,80,false,"parking",300,900);
    energy_position(true,true,50,-3,0);
    uptime+=1800*SECOND;
    energy_position(true,true,50,-3,0);
    expect_energy(ext,-1,false,"home",120,900);
    plan.longitude_e6=2000000;
    energy_sync(&plan);
    expect_energy(ext,-1,false,"parking",60,300);
    energy_position(true,false,50,2,35);
    expect_energy(ext,-1,true,"departure",2,60);
    expect_energy(bat,80,true,"departure",60,60);
    uptime+=89*SECOND;
    expect_energy(ext,-1,true,"departure",2,60);
    uptime+=SECOND;
    expect_energy(ext,-1,true,"driving",8,60);
    energy_position(true,false,50,2,70);
    expect_energy(ext,-1,true,"driving",4,60);
    energy_position(true,false,50,2,65);
    expect_energy(ext,-1,true,"driving",4,60);
    energy_position(true,false,50,2,55);
    expect_energy(ext,-1,true,"driving",8,60);
    expect_energy(bat,80,true,"driving",60,180);
    plan.guard=true;
    energy_sync(&plan);
    expect_energy(ext,-1,true,"driving",2,60);
    expect_energy(ext,-1,false,"guard",5,60);
    assert(energy_probe_seconds()==2);
    expect_energy(bat,80,false,"guard",60,180);
    expect_energy(bat,20,false,"guard",120,360);
    plan.live_seconds=900;
    energy_sync(&plan);
    expect_energy(ext,-1,false,"live",1,30);
    expect_energy(bat,29,false,"guard",120,360);
    expect_energy(bat,34,false,"guard",120,360);
    expect_energy(bat,35,false,"live",60,60);
    expect_energy(bat,10,true,"reserve",1800,7200);
    assert(energy_reserve());
    expect_energy(bat,14,false,"reserve",1800,7200);
    expect_energy(bat,15,false,"guard",120,360);
    expect_energy(POWER_SOURCE_UNKNOWN,70,true,"unknown",900,3600);
    expect_energy(bat,-1,true,"unknown",900,3600);
    expect_energy(bat,70,true,"live",60,60);
    energy_sleep(899*SECOND);
    uptime=0;
    expect_energy(ext,-1,false,"live",1,30);
    uptime=SECOND;
    expect_energy(ext,-1,false,"guard",5,60);
    energy_sync(&plan);
    expect_energy(ext,-1,false,"live",1,30);
    plan.live_seconds=0;
    energy_sync(&plan);
    expect_energy(ext,-1,false,"guard",5,60);
    energy_sync(NULL);
    assert(!energy_enabled());
    expect_energy(ext,-1,false,"manual",1,30);
    energy_sync(&plan);
    energy_reset();
    expect_energy(bat,10,false,"manual",120,120);
}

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
    assert(power_cycle_action(POWER_SOURCE_EXTERNAL,false,false,29999999,30)==POWER_CYCLE_WAIT);
    assert(power_cycle_action(POWER_SOURCE_EXTERNAL,false,false,30000000,30)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_EXTERNAL,false,false,240000000,30)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,false,false,10000000,300)==POWER_CYCLE_SLEEP);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,false,false,300000000,300)==POWER_CYCLE_SLEEP);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,false,true,299999999,300)==POWER_CYCLE_WAIT);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,false,true,300000000,300)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_UNKNOWN,false,false,0,900)==POWER_CYCLE_SLEEP);
    assert(power_cycle_action(POWER_SOURCE_UNKNOWN,false,true,899999999,900)==POWER_CYCLE_WAIT);
    assert(power_cycle_action(POWER_SOURCE_UNKNOWN,false,true,900000000,900)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_EXTERNAL,true,false,120000000,30)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,true,false,299999999,300)==POWER_CYCLE_WAIT);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,true,false,300000000,300)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,true,false,900000000,900)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_UNKNOWN,true,false,900000000,900)==POWER_CYCLE_MEASURE);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,true,false,60000000,60)==POWER_CYCLE_MEASURE);
    assert(cycle_sleep_us(60,42000000)==18000000);
    assert(cycle_sleep_us(60,71000000)==1000000);
    assert(cycle_sleep_us(120,40000000)==80000000);
    for(int percent=-1;percent<=101;percent++) {
        bool charged=percent>=50 && percent<=100;
        assert(!power_motion_enabled(POWER_SOURCE_BATTERY,percent));
        assert(power_record_interval(POWER_SOURCE_BATTERY,percent,true)==(percent>=0 && percent<=100?60:900));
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
    uint32_t elapsed=0;
    unsigned send=power_send_interval(POWER_SOURCE_BATTERY,75,true);
    for(unsigned i=0;i<20;i++) {
        assert(elapsed<send);
        elapsed=battery_upload_elapsed(elapsed,60000000);
    }
    assert(elapsed==send);
    assert(battery_upload_elapsed(UINT32_MAX,60000000)==UINT32_MAX);
    assert(battery_upload_elapsed(900,300000000)==send);
    assert(battery_upload_elapsed(1140,121000000)>=send);
    power_timing_t debug={30,5,120,60,2,300,1,40,120};
    assert(power_timing_valid(&debug));
    power_set_timing(&debug);
    assert(power_interval(POWER_SOURCE_BATTERY,40)==60 && power_interval(POWER_SOURCE_BATTERY,39)==300);
    assert(power_send_every(POWER_SOURCE_BATTERY,40)==2 && power_send_every(POWER_SOURCE_BATTERY,39)==1);
    assert(power_record_interval(POWER_SOURCE_EXTERNAL,-1,true)==5 && power_send_interval(POWER_SOURCE_EXTERNAL,-1,false)==120);
    assert(power_interval(POWER_SOURCE_UNKNOWN,-1)==300);
    assert(power_record_interval(POWER_SOURCE_BATTERY,80,true)==120);
    assert(power_record_interval(POWER_SOURCE_BATTERY,35,true)==120);
    assert(power_record_interval(POWER_SOURCE_UNKNOWN,35,true)==300);
    assert(power_record_interval(POWER_SOURCE_BATTERY,35,false)==300);
    assert(power_send_interval(POWER_SOURCE_BATTERY,80,true)==120);
    power_timing_t invalid=debug;
    invalid.bat_moving_record=59;assert(!power_timing_valid(&invalid));
    invalid.bat_moving_record=86401;assert(!power_timing_valid(&invalid));
    invalid.bat_moving_record=86400;assert(power_timing_valid(&invalid));
    invalid=debug;invalid.ext_moving_record=1;
    assert(!power_timing_valid(&invalid));power_set_timing(&invalid);
    assert(power_timing()->ext_moving_record==5);
    invalid=debug;invalid.bat_send_every=0;assert(!power_timing_valid(&invalid));
    invalid=debug;invalid.low_battery=100;assert(!power_timing_valid(&invalid));
    assert(!power_live_tracking(POWER_SOURCE_EXTERNAL));
    power_timing_t live={5,2,30,60,1,120,1,50,60};
    power_set_timing(&live);
    assert(power_live_tracking(POWER_SOURCE_EXTERNAL));
    assert(!power_live_tracking(POWER_SOURCE_BATTERY) && !power_live_tracking(POWER_SOURCE_UNKNOWN));
    assert(power_record_interval(POWER_SOURCE_EXTERNAL,-1,false)==1);
    assert(power_record_interval(POWER_SOURCE_EXTERNAL,-1,true)==1);
    assert(power_send_interval(POWER_SOURCE_BATTERY,80,true)==60);
    assert(power_send_interval(POWER_SOURCE_BATTERY,20,false)==120);
    assert(!live_upload_due(4,3000000));
    assert(!live_upload_due(9,29999999));
    assert(live_upload_due(10,9000000));
    assert(live_upload_due(11,10000000));
    assert(live_upload_due(0,30000000));
    live.ext_send=31;power_set_timing(&live);
    assert(!power_live_tracking(POWER_SOURCE_EXTERNAL));
    power_timing_t eco={60,20,900,600,3,1800,4,50,120};
    power_set_timing(&eco);
    assert(power_record_interval(POWER_SOURCE_EXTERNAL,-1,true)==20);
    assert(power_record_interval(POWER_SOURCE_BATTERY,50,false)==600);
    assert(power_record_interval(POWER_SOURCE_BATTERY,49,false)==1800);
    assert(power_record_interval(POWER_SOURCE_BATTERY,50,true)==120);
    assert(power_record_interval(POWER_SOURCE_BATTERY,49,true)==120);
    assert(power_send_interval(POWER_SOURCE_BATTERY,50,true)==1800);
    assert(power_send_interval(POWER_SOURCE_BATTERY,49,true)==7200);
    adaptive_energy();
    puts("PASS: automatic power modes, sleep continuity, Live expiry, battery curve, source classification, external no-sleep policy, ADC failure and cycle deadlines");
}
