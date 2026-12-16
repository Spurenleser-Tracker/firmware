#include "a7670_fix.h"
#include "motion_policy.h"
#include "firmware_identity.h"
#include <assert.h>

static motion_state_t sample(motion_tracker_t *tracker,unsigned seconds,double east,double speed)
{
    return motion_observe(tracker,(uint64_t)seconds*1000000,true,52,21+east/68458.0,speed);
}

static void test_motion(void)
{
    motion_tracker_t m;
    motion_reset(&m);
    assert(sample(&m,0,0,9.4)==MOTION_UNKNOWN);
    assert(sample(&m,30,-12,20.6)==MOTION_UNKNOWN);
    assert(sample(&m,60,10,23.219)==MOTION_STATIONARY);
    for(unsigned t=61;t<121;t++)
        assert(sample(&m,t,t%2?12:-12,18)==MOTION_STATIONARY);
    assert(sample(&m,122,45,20)==MOTION_STATIONARY && m.moving_segments==1);
    assert(sample(&m,124,-50,20)==MOTION_STATIONARY && m.moving_segments==1);
    assert(sample(&m,126,0,20)==MOTION_STATIONARY && !m.moving_segments);
    assert(sample(&m,128,133,70)==MOTION_STATIONARY);
    assert(sample(&m,137,165,57)==MOTION_STATIONARY);
    assert(sample(&m,148,80,13)==MOTION_STATIONARY);
    assert(sample(&m,158,0,9)==MOTION_STATIONARY);
    for(unsigned t=160;t<=220;t+=2)
        assert(sample(&m,t,43+(t-160)/2,70)==MOTION_STATIONARY);
    assert(sample(&m,222,0,0)==MOTION_STATIONARY);
    for(unsigned t=224;t<230;t+=2)
        assert(sample(&m,t,110+(t-224)*10,0)==MOTION_STATIONARY);
    assert(sample(&m,230,170,0)==MOTION_STATIONARY);
    assert(sample(&m,232,185,0)==MOTION_MOVING && !m.moving_segments);
    for(unsigned t=262;t<412;t+=30) {
        motion_observe(&m,(uint64_t)(t-1)*1000000,false,0,0,0);
        assert(sample(&m,t,175,18)==MOTION_MOVING);
    }
    assert(sample(&m,412,177,18)==MOTION_STATIONARY);

    motion_reset(&m);
    for(unsigned t=0;t<=60;t++)sample(&m,t,0,12);
    for(unsigned t=62;t<150;t+=2)assert(sample(&m,t,t-60,4)==MOTION_STATIONARY);
    assert(sample(&m,150,90,4)==MOTION_MOVING);

    motion_reset(&m);
    for(unsigned t=0;t<=60;t+=30)sample(&m,t,0,0);
    assert(sample(&m,90,120,20)==MOTION_STATIONARY);
    assert(sample(&m,181,300,20)==MOTION_STATIONARY && m.moving_segments==1);
    assert(sample(&m,183,300,20)==MOTION_STATIONARY);
    assert(sample(&m,185,300,20)==MOTION_STATIONARY);
    assert(sample(&m,187,300,20)==MOTION_MOVING);

    motion_reset(&m);
    for(unsigned t=0;t<=60;t+=30)sample(&m,t,0,0);
    for(unsigned t=62;t<242;t+=2)assert(sample(&m,t,60,0)==MOTION_STATIONARY);
    assert(sample(&m,242,60,0)==MOTION_MOVING);

    motion_reset(&m);
    for(unsigned t=0;t<=60;t+=2)sample(&m,t,0,0);
    for(unsigned t=62;t<=82;t+=2)assert(sample(&m,t,105+(t-62)*3,70)==MOTION_STATIONARY);
    assert(sample(&m,84,8,70)==MOTION_STATIONARY && !m.moving_segments);
    for(unsigned t=86;t<110;t+=2)assert(sample(&m,t,120,0)==MOTION_STATIONARY);
    assert(sample(&m,110,120,0)==MOTION_MOVING);
}

int main(void)
{
    test_motion();
    tracker_fix_t fix;
    char valid[]="+CGNSSINFO: 3,16,,08,09,52.3,S,21.1,W,151226,224345.02,139.0,2,43.97,2.86,1.57,2.3";
    assert(a7670_fix(valid,&fix));
    assert(!strcmp(fix.utc,"20261215224345.020") && fix.latitude==-52.3 && fix.longitude==-21.1);
    assert(fabs(fix.speed_kmh-3.704)<0.001 && fix.course==43.97 && fix.hdop==1.57);
    char empty[]="+CGNSSINFO: ,,,,,,,,,,,,,,,,,";
    char bad[]="+CGNSSINFO: 3,16,,08,09,52.3,N,21.1,E,310226,224345.00,139.0,,,2.86,1.57,2.3,05";
    char still[]="+CGNSSINFO: 3,16,,08,09,52.3,N,21.1,E,151226,224345.00,139.0,,,2.86,1.57,2.3,05";
    assert(!a7670_fix(empty,&fix) && !a7670_fix(bad,&fix));
    assert(a7670_fix(still,&fix) && fix.speed_kmh==0 && fix.course==-1);
    double lat[]={52,52,52,52,52.00005},lon[]={21,21,21,21,21};
    assert(fix_cluster(lat,lon,5,10));
    lon[4]+=0.01;
    assert(!fix_cluster(lat,lon,5,10));
    assert(!strcmp(TRACKER_BOARD_ID,"lilygo_t_call_a7670_v1_0"));
}
