#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef enum {
    MOTION_UNKNOWN,
    MOTION_STATIONARY,
    MOTION_MOVING
} motion_state_t;

typedef struct {
    motion_state_t state;
    bool have_point;
    bool rapid_probe;
    uint64_t last_time_us;
    double last_latitude;
    double last_longitude;
    bool have_anchor;
    double anchor_latitude;
    double anchor_longitude;
    uint64_t quiet_start_us;
    unsigned quiet_fixes;
    unsigned moving_segments;
#ifdef TRACKER_TCALL
    double departure_radius;
    uint64_t departure_us;
    unsigned far_fixes;
    uint64_t far_since_us;
#endif
} motion_tracker_t;

typedef struct {
    bool have_fix;
    double latitude;
    double longitude;
    unsigned moving_cycles;
} battery_motion_t;

void battery_motion_observe(battery_motion_t *motion, bool valid, double latitude, double longitude, double speed_kmh);

double motion_distance_m(double lat1, double lon1, double lat2, double lon2);
void motion_reset(motion_tracker_t *tracker);
motion_state_t motion_observe(motion_tracker_t *tracker, uint64_t now_us, bool valid,
                              double latitude, double longitude, double speed_kmh);
bool motion_probe_active(const motion_tracker_t *tracker);

#define FIX_MEDIAN_MAX 8
// Component-wise median of fixes taken while the receiver settles; false when count is 0.
bool fix_median(const double *latitudes, const double *longitudes, unsigned count,
                double *latitude, double *longitude);

bool fix_cluster(const double *latitudes,const double *longitudes,unsigned count,double radius);

// Running mean of fixes taken at one spot, kept across deep sleep, so a parked tracker
// reports one converging position instead of a fresh, independently noisy fix each wake.
#define STAY_RADIUS_M 25.0
#define STAY_MAX_WEIGHT 20u
#define STAY_MOVING_KMH 3.0
// The first fix after a wake can land tens of metres off and report a false speed. Within
// STAY_FAR_M it does not end a stay alone: the tracker has left once STAY_LEAVE_FIXES wake
// fixes in a row fall outside the radius.
#define STAY_FAR_M 70.0
#define STAY_LEAVE_FIXES 3u
typedef struct {
    uint32_t magic;
    uint32_t count;
    double latitude;
    double longitude;
    uint32_t away;
    double away_latitude;
    double away_longitude;
} stay_anchor_t;

void stay_observe(stay_anchor_t *stay, bool wake_fix, double speed_kmh, double *latitude, double *longitude);

// A point is recorded off-schedule when the course over ground turns this much since the last
// recorded point; below the speed limit the module's course is too noisy to use.
#define TURN_MIN_DEGREES 30.0
#define TURN_MIN_SPEED_KMH 10.0
bool turn_detected(double recorded_course, double course, double speed_kmh);
