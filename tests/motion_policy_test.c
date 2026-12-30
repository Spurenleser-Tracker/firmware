#include "motion_policy.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>

#define S UINT64_C(1000000)

static motion_state_t observe(motion_tracker_t *tracker, unsigned seconds, double east_m, double speed)
{
    return motion_observe(tracker, (uint64_t)seconds * S, true, 52.0, 21.0 + east_m / 68000.0, speed);
}

static motion_state_t observe_ms(motion_tracker_t *tracker, uint64_t milliseconds, double east_m, double speed)
{
    return motion_observe(tracker, milliseconds * 1000, true, 52.0, 21.0 + east_m / 68000.0, speed);
}

int main(void)
{
    battery_motion_t battery = {0};
    battery_motion_observe(&battery, true, 52, 21, 0);
    battery_motion_observe(&battery, true, 52.0005, 21, 13.33);
    battery_motion_observe(&battery, true, 52.0027, 21, 2.96);
    assert(!battery.moving_cycles);
    battery_motion_observe(&battery, true, 52.01, 21, 32.41);
    assert(battery.moving_cycles == 2);
    battery_motion_observe(&battery, true, 52.01, 21, 0);
    assert(battery.moving_cycles == 1);
    battery_motion_observe(&battery, true, 52.012, 21, 0);
    assert(battery.moving_cycles == 2);
    battery_motion_observe(&battery, false, 0, 0, 0);
    assert(battery.moving_cycles == 1);
    battery_motion_observe(&battery, true, 52.012, 21, 0);
    assert(!battery.moving_cycles);
    battery_motion_observe(&battery, true, 52.013, 21, 6);
    assert(battery.moving_cycles == 2);
    battery_motion_observe(&battery, false, 0, 0, 0);
    battery_motion_observe(&battery, false, 0, 0, 0);
    assert(!battery.moving_cycles);

    motion_tracker_t tracker;
    motion_reset(&tracker);
    tracker.rapid_probe = true;
    observe(&tracker, 0, 0, 0);
    assert(observe(&tracker, 5, 6, 12) == MOTION_UNKNOWN);
    assert(observe(&tracker, 10, 32, 16) == MOTION_UNKNOWN);
    assert(observe(&tracker, 15, 58, 18) == MOTION_MOVING);

    motion_reset(&tracker);
    assert(motion_observe(&tracker, 0, true, 52, 21, 0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 30, 0, 0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 60, 2, 0.2) == MOTION_STATIONARY);
    assert(!motion_probe_active(&tracker));

    motion_reset(&tracker);
    assert(observe_ms(&tracker, 0, 0, 0) == MOTION_UNKNOWN);
    assert(observe_ms(&tracker, 29900, 0, 0) == MOTION_UNKNOWN);
    assert(observe_ms(&tracker, 59800, 0, 0) == MOTION_UNKNOWN);
    assert(observe_ms(&tracker, 89700, 0, 0) == MOTION_STATIONARY);

    motion_reset(&tracker);
    observe(&tracker, 0, 0, 0);
    assert(observe(&tracker, 30, 12, 2.0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 60, 25, 2.0) == MOTION_MOVING);
    assert(motion_probe_active(&tracker));

    motion_reset(&tracker);
    observe(&tracker, 0, 0, 0);
    assert(observe(&tracker, 30, 12, 2.0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 60, 1, 0.2) == MOTION_UNKNOWN);
    assert(observe(&tracker, 90, 2, 0.2) == MOTION_UNKNOWN);
    assert(observe(&tracker, 120, 3, 0.2) == MOTION_STATIONARY);

    motion_reset(&tracker);
    observe(&tracker, 0, 0, 0);
    assert(observe(&tracker, 30, 0, 0) == MOTION_UNKNOWN);
    assert(motion_observe(&tracker, 45 * S, true, NAN, 21, 0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 60, 0, 0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 90, 0, 0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 120, 0, 0) == MOTION_STATIONARY);

    motion_reset(&tracker);
    observe(&tracker, 0, 0, 0);
    observe(&tracker, 30, 12, 2.0);
    assert(observe(&tracker, 60, 25, 2.0) == MOTION_MOVING);
    assert(motion_observe(&tracker, 90 * S, false, 0, 0, 0) == MOTION_MOVING);
    assert(observe(&tracker, 120, 25, 0.1) == MOTION_MOVING);
    assert(observe(&tracker, 240, 26, 0.1) == MOTION_MOVING);
    assert(observe(&tracker, 300, 27, 0.1) == MOTION_MOVING);
    assert(observe(&tracker, 360, 28, 0.1) == MOTION_MOVING);
    assert(observe(&tracker, 420, 29, 0.1) == MOTION_STATIONARY);

    motion_reset(&tracker);
    observe(&tracker, 0, 0, 0);
    assert(observe(&tracker, 30, 12, 2.0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 150, 25, 2.0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 180, 26, 0.1) == MOTION_UNKNOWN);

    motion_reset(&tracker);
    observe(&tracker, 0, 0, 0);
    assert(motion_observe(&tracker, 30 * S, true, 60.0, 40.0, 2.0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 60, 12, 2.0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 90, 25, 2.0) == MOTION_MOVING);

    motion_reset(&tracker);
    observe(&tracker, 0, 0, 0);
    assert(observe(&tracker, 30, 12, 2.0) == MOTION_UNKNOWN);
    assert(observe(&tracker, 60, 25, 2.0) == MOTION_MOVING);
    assert(observe(&tracker, 60, 40, 4.0) == MOTION_MOVING);
    assert(observe(&tracker, 90, 40, 0.1) == MOTION_MOVING);

    double lat = 0, lon = 0;
    assert(!fix_median(NULL, NULL, 0, &lat, &lon));
    double lats[] = {52.30478, 52.30490, 52.30477, 52.30479, 52.30420};
    double lons[] = {21.08581, 21.08572, 21.08700, 21.08580, 21.08582};
    assert(fix_median(lats, lons, 5, &lat, &lon));
    assert(lat == 52.30478 && lon == 21.08581);
    assert(fix_median(lats, lons, 4, &lat, &lon));
    assert(fabs(lat - 52.304785) < 1e-9 && fabs(lon - 21.085805) < 1e-9);

    stay_anchor_t stay = {0};
    double la = 52.0, lo = 21.0;
    stay_observe(&stay, false, 0.0, &la, &lo);
    assert(la == 52.0 && lo == 21.0 && stay.count == 1);
    la = 52.0001; lo = 21.0;
    stay_observe(&stay, false, 0.0, &la, &lo);
    assert(fabs(la - 52.00005) < 1e-9 && stay.count == 2);
    for (unsigned i = 0; i < 40; i++) {
        la = 52.0; lo = 21.0;
        stay_observe(&stay, false, 0.0, &la, &lo);
    }
    assert(stay.count == STAY_MAX_WEIGHT && fabs(la - 52.0) < 1e-5);
    la = 52.001; lo = 21.0;
    stay_observe(&stay, false, 0.0, &la, &lo);
    assert(la == 52.001 && stay.count == 1);
    la = 52.00105; lo = 21.0;
    stay_observe(&stay, false, 12.0, &la, &lo);
    assert(la == 52.00105 && stay.count == 0);
    la = 52.0011; lo = 21.0;
    stay_observe(&stay, false, 0.0, &la, &lo);
    assert(la == 52.0011 && stay.count == 1);

    // Wake fixes: a noisy fix or a false speed near the stay keeps it, three in a row move it.
    stay_anchor_t parked = {0};
    for (unsigned i = 0; i < 5; i++) {
        la = 52.0; lo = 21.0;
        stay_observe(&parked, true, 0.0, &la, &lo);
    }
    assert(parked.count == 5);
    la = 52.00045; lo = 21.0;
    stay_observe(&parked, true, 0.0, &la, &lo);
    assert(la == 52.0 && parked.count == 5 && parked.away == 1);
    la = 52.0004; lo = 21.0;
    stay_observe(&parked, true, 7.6, &la, &lo);
    assert(la == 52.0 && parked.count == 5 && parked.away == 2);
    la = 52.0001; lo = 21.0;
    stay_observe(&parked, true, 0.0, &la, &lo);
    assert(parked.count == 6 && parked.away == 0 && fabs(la - 52.0000167) < 1e-6);
    for (unsigned i = 0; i < 3; i++) {
        la = 52.0005 + i * 0.00001; lo = 21.0;
        stay_observe(&parked, true, 0.0, &la, &lo);
    }
    assert(parked.count == 1 && parked.away == 0 && fabs(la - 52.00051) < 1e-9);
    la = 52.002; lo = 21.0;
    stay_observe(&parked, true, 0.0, &la, &lo);
    assert(la == 52.002 && parked.count == 1);
    la = 52.0027; lo = 21.0;
    stay_observe(&parked, true, 0.0, &la, &lo);
    assert(la == 52.0027 && parked.count == 1 && parked.away == 0);
    la = 52.0021; lo = 21.0;
    stay_observe(&parked, false, 12.0, &la, &lo);
    assert(la == 52.0021 && parked.count == 0);

    assert(!turn_detected(-1, 90, 50));
    assert(!turn_detected(90, -1, 50));
    assert(!turn_detected(90, 150, 9.9));
    assert(!turn_detected(90, 119, 50));
    assert(turn_detected(90, 120, 50));
    assert(turn_detected(350, 20, 50));
    assert(!turn_detected(350, 10, 50));
    puts("motion policy tests passed");
}
