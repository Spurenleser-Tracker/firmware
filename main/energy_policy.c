#include "energy_policy.h"
#include "motion_policy.h"
#include "esp_attr.h"
#include "esp_timer.h"
#include <math.h>

#define SECOND UINT64_C(1000000)

typedef enum {
    MANUAL, UNKNOWN_POWER, PARKING, HOME, GUARD, DEPARTURE, DRIVING, RESERVE, LIVE
} energy_mode_t;

typedef struct {
    energy_plan_t plan;
    bool enabled, near_home, home_confirmed, moving, highway, reserve, low;
    uint64_t wake_offset, live_until, home_since, moving_since;
} energy_state_t;

static RTC_DATA_ATTR energy_state_t state;
static energy_mode_t mode;

static uint64_t now_us(void)
{
    // GNSS and modem clock corrections must never renew a temporary Live request.
    return state.wake_offset + esp_timer_get_time();
}

void energy_reset(void)
{
    state=(energy_state_t){0};
    mode=MANUAL;
}

void energy_sleep(uint64_t delay_us)
{
    state.wake_offset=now_us()+delay_us;
}

void energy_sync(const energy_plan_t *plan)
{
    if(!plan) {
        energy_reset();
        return;
    }
    if(!plan->home || !state.plan.home || plan->latitude_e6!=state.plan.latitude_e6 ||
       plan->longitude_e6!=state.plan.longitude_e6) {
        state.near_home=false;
        state.home_confirmed=false;
    }
    state.enabled=true;
    state.plan=*plan;
    state.live_until=now_us()+plan->live_seconds*SECOND;
}

bool energy_enabled(void) {return state.enabled;}
bool energy_reserve(void) {return mode==RESERVE;}

const char *energy_mode(void)
{
    static const char *const names[]={"manual","unknown","parking","home","guard","departure","driving","reserve","live"};
    return names[mode];
}

void energy_position(bool valid,bool stationary,double latitude,double longitude,double speed_kmh)
{
    if(!state.enabled)return;
    if(valid && isfinite(speed_kmh))state.highway=speed_kmh>=(state.highway?60:70);
    bool near=state.plan.home && stationary && valid &&
        motion_distance_m(latitude,longitude,state.plan.latitude_e6/1e6,state.plan.longitude_e6/1e6)
        <= (state.home_confirmed?150:100);
    if(near && !state.near_home)state.home_since=now_us();
    state.near_home=near;
    state.home_confirmed=near && now_us()-state.home_since>=1800*SECOND;
}

static energy_mode_t select_mode(power_source_t source,int percent,bool moving)
{
    uint64_t now=now_us();
    if(moving && !state.moving)state.moving_since=now;
    state.moving=moving;
    if(source==POWER_SOURCE_UNKNOWN)return UNKNOWN_POWER;
    if(source==POWER_SOURCE_BATTERY) {
        if(percent<0 || percent>100)return UNKNOWN_POWER;
        state.reserve=percent<(state.reserve?15:11);
        state.low=percent<(state.low?35:30);
        if(state.reserve)return RESERVE;
    }
    if(now<state.live_until && (source==POWER_SOURCE_EXTERNAL || !state.low))return LIVE;
    if(moving)return now-state.moving_since<90*SECOND?DEPARTURE:DRIVING;
    if(state.plan.guard)return GUARD;
    return state.home_confirmed?HOME:PARKING;
}

static power_timing_t external(power_timing_t timing,unsigned seconds,unsigned send)
{
    timing.ext_record=seconds<5?5:seconds;
    timing.ext_moving_record=seconds;
    timing.ext_send=send;
    return timing;
}

static power_timing_t battery(power_timing_t timing,unsigned seconds,unsigned count)
{
    timing.bat_record=timing.low_record=timing.bat_moving_record=seconds;
    timing.bat_send_every=timing.low_send_every=count;
    return timing;
}

power_timing_t energy_timing(power_timing_t manual,power_source_t source,int percent,bool moving)
{
    mode=state.enabled?select_mode(source,percent,moving):MANUAL;
    if(mode==MANUAL)return manual;
    if(source==POWER_SOURCE_EXTERNAL) {
        switch(mode) {
        case LIVE: return external(manual,2,30);
        case DEPARTURE: return external(manual,2,60);
        case DRIVING: return external(manual,state.plan.guard?2:state.highway?4:8,60);
        case GUARD: return external(manual,5,60);
        case HOME: return external(manual,120,900);
        default: return external(manual,60,300);
        }
    }
    switch(mode) {
    case RESERVE: return battery(manual,1800,4);
    case UNKNOWN_POWER: return battery(manual,900,4);
    case LIVE: return battery(manual,60,1);
    case DEPARTURE: return battery(manual,state.low?120:60,1);
    case DRIVING: return battery(manual,state.low?120:60,3);
    case GUARD: return battery(manual,state.low?120:60,3);
    case HOME: return battery(manual,state.low?1800:900,4);
    default: return battery(manual,state.low?600:300,3);
    }
}

unsigned energy_probe_seconds(void)
{
    if(mode==HOME)return 10;
    if(mode==PARKING)return 5;
    return 2;
}
