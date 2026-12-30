#include "motion_policy.h"
#include <math.h>
#include <string.h>

#define MIN_SAMPLE_US UINT64_C(25000000)
#define MAX_GAP_US UINT64_C(90000000)
#define INITIAL_QUIET_US UINT64_C(60000000)
#define STOP_QUIET_US UINT64_C(180000000)
#define MAX_PLAUSIBLE_SPEED_KMH 200.0

double motion_distance_m(double lat1, double lon1, double lat2, double lon2)
{
    const double radians = 0.017453292519943295;
    double dlat = (lat2 - lat1) * radians;
    double dlon = (lon2 - lon1) * radians;
    double a = sin(dlat / 2) * sin(dlat / 2) + cos(lat1 * radians) * cos(lat2 * radians) *
               sin(dlon / 2) * sin(dlon / 2);
    if (a > 1) a = 1;
    return 6371000.0 * 2 * atan2(sqrt(a), sqrt(1 - a));
}

void battery_motion_observe(battery_motion_t *motion, bool valid, double latitude, double longitude, double speed_kmh)
{
    bool moving = false;
    if (valid) {
        if (motion->have_fix) {
            double step = motion_distance_m(motion->latitude, motion->longitude, latitude, longitude);
            // Wake fixes can report speed while parked. Require displacement as well.
            double radius = motion->moving_cycles ? STAY_RADIUS_M : STAY_FAR_M;
            double departure = motion->moving_cycles ? STAY_FAR_M : 300.0;
            moving = step > departure || (step > radius && speed_kmh >= STAY_MOVING_KMH);
        } else {
            moving = speed_kmh >= 20;
        }
        motion->have_fix = true;
        motion->latitude = latitude;
        motion->longitude = longitude;
    }
    if (moving) motion->moving_cycles = 2;
    else if (motion->moving_cycles) motion->moving_cycles--;
}

void motion_reset(motion_tracker_t *tracker)
{
    memset(tracker, 0, sizeof(*tracker));
    tracker->state = MOTION_UNKNOWN;
}

#ifdef TRACKER_TCALL
#define TCALL_RADIUS_M 40.0

static void start_cluster(motion_tracker_t *tracker,uint64_t now,double lat,double lon)
{
    tracker->have_anchor=true;
    tracker->anchor_latitude=lat;
    tracker->anchor_longitude=lon;
    tracker->quiet_start_us=now;
    tracker->quiet_fixes=1;
    tracker->moving_segments=0;
}

motion_state_t motion_observe(motion_tracker_t *tracker,uint64_t now,bool valid,
                              double lat,double lon,double speed_kmh)
{
    // A7670E can report road speeds while stationary even at HDOP below 1.
    if(!valid || !isfinite(lat) || !isfinite(lon) || fabs(lat)>90 || fabs(lon)>180 ||
       !isfinite(speed_kmh) || speed_kmh<0) {
        // A missing 1 Hz sample is common. Only a prolonged gap breaks the stop window.
        return tracker->state;
    }
    if(tracker->have_point && now<=tracker->last_time_us)return tracker->state;
    if(tracker->have_point && now-tracker->last_time_us>MAX_GAP_US) {
        tracker->moving_segments=0;
        if(tracker->state!=MOTION_STATIONARY)tracker->have_anchor=false;
    }
    double radius=motion_distance_m(tracker->anchor_latitude,tracker->anchor_longitude,lat,lon);
    if(!tracker->have_anchor || (tracker->state==MOTION_MOVING && radius>TCALL_RADIUS_M)) {
        start_cluster(tracker,now,lat,lon);
    } else if(radius<=TCALL_RADIUS_M) {
        tracker->moving_segments=0;
        // After startup only absorb nearby drift, much more slowly than a walking pace.
        if(tracker->quiet_fixes<5 && tracker->state!=MOTION_MOVING) {
            double weight=1.0/(tracker->quiet_fixes+1);
            tracker->anchor_latitude+=(lat-tracker->anchor_latitude)*weight;
            tracker->anchor_longitude+=(lon-tracker->anchor_longitude)*weight;
        } else if(tracker->state==MOTION_STATIONARY && radius<30.0) {
            tracker->anchor_latitude+=(lat-tracker->anchor_latitude)/64.0;
            tracker->anchor_longitude+=(lon-tracker->anchor_longitude)/64.0;
        }
        tracker->quiet_fixes++;
        uint64_t required=tracker->state==MOTION_MOVING?STOP_QUIET_US:INITIAL_QUIET_US;
        if(tracker->quiet_fixes>=3 && now-tracker->quiet_start_us>=required)
            tracker->state=MOTION_STATIONARY;
    } else {
        double previous=motion_distance_m(tracker->anchor_latitude,tracker->anchor_longitude,
                                   tracker->last_latitude,tracker->last_longitude);
        double step=motion_distance_m(tracker->last_latitude,tracker->last_longitude,lat,lon);
        double limit=MAX_PLAUSIBLE_SPEED_KMH*(now-tracker->last_time_us)/3600000.0+TCALL_RADIUS_M;
        // Reject alternating jumps across the anchor before counting evidence of travel.
        bool consistent=tracker->moving_segments && step<=limit && step*step<radius*radius+previous*previous;
        if(!consistent) {
            tracker->departure_us=now;
            tracker->departure_radius=radius;
            tracker->moving_segments=0;
            tracker->far_fixes=0;
        }
        tracker->moving_segments++;
        if(radius>100.0) {
            if(!tracker->far_fixes)tracker->far_since_us=now;
            tracker->far_fixes++;
        } else tracker->far_fixes=0;

        uint64_t elapsed=now-tracker->departure_us;
        // A single indoor excursion can stay beyond 100 m for several 2 s samples.
        uint64_t far_elapsed=now-tracker->far_since_us;
        bool far=tracker->far_fixes>=3 && (far_elapsed>=24000000 || (radius>=180.0 && far_elapsed>=6000000));
        bool outward=tracker->moving_segments>=4 && elapsed>=45000000 && radius>=85.0 &&
                      radius>=tracker->departure_radius+30.0;
        if(far || outward || (tracker->moving_segments>=3 && elapsed>=STOP_QUIET_US)) {
            tracker->state=MOTION_MOVING;
            start_cluster(tracker,now,lat,lon);
        }
    }
    tracker->have_point=true;
    tracker->last_time_us=now;
    tracker->last_latitude=lat;
    tracker->last_longitude=lon;
    return tracker->state;
}
#else
static void reset_quiet(motion_tracker_t *tracker)
{
    tracker->have_anchor = false;
    tracker->quiet_fixes = 0;
    tracker->quiet_start_us = 0;
}

static void reset_evidence(motion_tracker_t *tracker)
{
    reset_quiet(tracker);
    tracker->moving_segments = 0;
    tracker->have_point = false;
}

motion_state_t motion_observe(motion_tracker_t *tracker, uint64_t now_us, bool valid,
                              double latitude, double longitude, double speed_kmh)
{
    if (!valid) {
        reset_evidence(tracker);
        return tracker->state;
    }
    if (!isfinite(latitude) || !isfinite(longitude) || !isfinite(speed_kmh) ||
        latitude < -90 || latitude > 90 || longitude < -180 || longitude > 180 || speed_kmh < 0) {
        reset_evidence(tracker);
        return tracker->state;
    }

    if (tracker->have_point && now_us <= tracker->last_time_us) return tracker->state;
    uint64_t elapsed = tracker->have_point ? now_us - tracker->last_time_us : 0;
    if (tracker->have_point && elapsed > MAX_GAP_US) {
        reset_quiet(tracker);
        tracker->moving_segments = 0;
        tracker->have_point = false;
    }
    uint64_t minimum = tracker->rapid_probe ? UINT64_C(5000000) : MIN_SAMPLE_US;
    if (tracker->have_point && elapsed < minimum) return tracker->state;

    double distance = tracker->have_point ? motion_distance_m(tracker->last_latitude, tracker->last_longitude,
                                                       latitude, longitude) : 0;
    double measured_speed_kmh = tracker->have_point ? distance / ((double)elapsed / 3600000000.0) / 1000.0 : 0;
    bool plausible = !tracker->have_point || measured_speed_kmh <= MAX_PLAUSIBLE_SPEED_KMH;
    if (!plausible) {
        reset_quiet(tracker);
        tracker->moving_segments = 0;
        return tracker->state;
    }
    bool motion_evidence = tracker->have_point && plausible &&
        (tracker->rapid_probe ? speed_kmh >= 3.0 && distance >= 12.0 : speed_kmh >= 1.5 && distance >= 8.0);
    bool quiet = speed_kmh < 1.0 && (!tracker->have_point || (plausible && distance <= 20.0));

    if (motion_evidence) {
        tracker->moving_segments++;
        reset_quiet(tracker);
        if (tracker->moving_segments >= 2) tracker->state = MOTION_MOVING;
    } else {
        tracker->moving_segments = 0;
        if (quiet) {
            if (!tracker->have_anchor) {
                tracker->have_anchor = true;
                tracker->anchor_latitude = latitude;
                tracker->anchor_longitude = longitude;
                tracker->quiet_start_us = now_us;
                tracker->quiet_fixes = 1;
            } else if (motion_distance_m(tracker->anchor_latitude, tracker->anchor_longitude,
                                  latitude, longitude) <= 20.0) {
                tracker->quiet_fixes++;
                uint64_t required = tracker->state == MOTION_MOVING ? STOP_QUIET_US : INITIAL_QUIET_US;
                if (tracker->quiet_fixes >= 3 && now_us - tracker->quiet_start_us >= required)
                    tracker->state = MOTION_STATIONARY;
            } else {
                tracker->anchor_latitude = latitude;
                tracker->anchor_longitude = longitude;
                tracker->quiet_start_us = now_us;
                tracker->quiet_fixes = 1;
            }
        } else {
            reset_quiet(tracker);
        }
    }

    tracker->have_point = true;
    tracker->last_time_us = now_us;
    tracker->last_latitude = latitude;
    tracker->last_longitude = longitude;
    return tracker->state;
}

#endif

bool motion_probe_active(const motion_tracker_t *tracker)
{
    return tracker->state != MOTION_STATIONARY;
}

static double median_of(const double *values, unsigned count)
{
    double sorted[FIX_MEDIAN_MAX];
    for (unsigned i = 0; i < count; i++) {
        unsigned j = i;
        for (; j > 0 && sorted[j - 1] > values[i]; j--) sorted[j] = sorted[j - 1];
        sorted[j] = values[i];
    }
    return count % 2 ? sorted[count / 2] : (sorted[count / 2 - 1] + sorted[count / 2]) / 2.0;
}

bool fix_median(const double *latitudes, const double *longitudes, unsigned count,
                double *latitude, double *longitude)
{
    if (count == 0 || count > FIX_MEDIAN_MAX) return false;
    *latitude = median_of(latitudes, count);
    *longitude = median_of(longitudes, count);
    return true;
}

bool fix_cluster(const double *latitudes,const double *longitudes,unsigned count,double radius)
{
    double lat,lon;
    if(!fix_median(latitudes,longitudes,count,&lat,&lon))return false;
    for(unsigned i=0;i<count;++i)
        if(motion_distance_m(lat,lon,latitudes[i],longitudes[i])>radius)return false;
    return true;
}

#define STAY_MAGIC 0x53544159u

static void stay_restart(stay_anchor_t *stay, uint32_t count, double latitude, double longitude)
{
    stay->magic = STAY_MAGIC;
    stay->count = count;
    stay->latitude = latitude;
    stay->longitude = longitude;
    stay->away = 0;
}

void stay_observe(stay_anchor_t *stay, bool wake_fix, double speed_kmh, double *latitude, double *longitude)
{
    bool moving = speed_kmh >= STAY_MOVING_KMH;
    if (stay->magic != STAY_MAGIC || stay->count == 0) {
        stay_restart(stay, moving ? 0 : 1, *latitude, *longitude);
        return;
    }
    double distance = motion_distance_m(stay->latitude, stay->longitude, *latitude, *longitude);
    bool doubtful = wake_fix && distance <= STAY_FAR_M;
    if (!doubtful && (moving || distance > STAY_RADIUS_M)) {
        stay_restart(stay, moving ? 0 : 1, *latitude, *longitude);
        return;
    }
    if (distance > STAY_RADIUS_M) {
        stay->away++;
        if (stay->away == 1) {
            stay->away_latitude = *latitude;
            stay->away_longitude = *longitude;
        } else {
            stay->away_latitude += (*latitude - stay->away_latitude) / stay->away;
            stay->away_longitude += (*longitude - stay->away_longitude) / stay->away;
        }
        if (stay->away >= STAY_LEAVE_FIXES)
            stay_restart(stay, 1, stay->away_latitude, stay->away_longitude);
        *latitude = stay->latitude;
        *longitude = stay->longitude;
        return;
    }
    stay->away = 0;
    if (stay->count < STAY_MAX_WEIGHT) stay->count++;
    stay->latitude += (*latitude - stay->latitude) / stay->count;
    stay->longitude += (*longitude - stay->longitude) / stay->count;
    *latitude = stay->latitude;
    *longitude = stay->longitude;
}

bool turn_detected(double recorded_course, double course, double speed_kmh)
{
    if (recorded_course < 0 || course < 0 || speed_kmh < TURN_MIN_SPEED_KMH) return false;
    double delta = fabs(course - recorded_course);
    if (delta > 180.0) delta = 360.0 - delta;
    return delta >= TURN_MIN_DEGREES;
}
