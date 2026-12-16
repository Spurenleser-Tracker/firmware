#pragma once
#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    double lat, lon;
} point_t;

typedef struct {
    point_t points[5], result;
    unsigned count;
    int last_second;
    double radius;
    bool ready;
} settle_t;

static double median5(double a[5])
{
    for (int i = 1; i < 5; ++i) {
        double value = a[i];
        int j = i;
        while (j && a[j-1] > value) {
            a[j] = a[j-1];
            --j;
        }
        a[j] = value;
    }
    return a[2];
}

static bool number(const char *text, double *value)
{
    char *end;
    *value = strtod(text, &end);
    return end != text && !*end && isfinite(*value);
}

static void settle_sample(settle_t *s, const char *info)
{
    char buf[192];
    size_t len = strcspn(info, "\r\n");
    if (len >= sizeof(buf)) return;
    memcpy(buf, info, len);
    buf[len] = 0;
    char *line = buf, *f[17];
    for (int i = 0; i < 17; ++i) {
        f[i] = strsep(&line, ",");
        if (!f[i]) return;
    }
    double lat, lon, utc, hdop, knots = 0;
    if (strcmp(f[0], "3") || !number(f[5], &lat) || !number(f[7], &lon) ||
        lat < 0 || lat > 90 || lon < 0 || lon > 180 ||
        (strcmp(f[6], "N") && strcmp(f[6], "S")) ||
        (strcmp(f[8], "E") && strcmp(f[8], "W")) ||
        !number(f[10], &utc) || utc < 0 || utc >= 240000 ||
        !number(f[15], &hdop) || hdop <= 0 || hdop > 2 ||
        (*f[12] && (!number(f[12], &knots) || knots * 1.852 > 5))) {
        s->count = 0;
        return;
    }
    int t = (int)utc;
    int second = t/10000*3600 + t/100%100*60 + t%100;
    if (s->count && second == s->last_second) return;
    if (s->count && (second < s->last_second || second - s->last_second > 6)) s->count = 0;
    s->last_second = second;
    if (s->count == 5) {
        memmove(s->points, s->points+1, 4*sizeof(point_t));
        --s->count;
    }
    s->points[s->count++] = (point_t){*f[6]=='S' ? -lat : lat, *f[8]=='W' ? -lon : lon};
    if (s->count < 5) return;
    double x[5], y[5];
    for (int i=0; i<5; ++i) {
        x[i] = s->points[i].lat;
        y[i] = s->points[i].lon;
    }
    s->result = (point_t){median5(x), median5(y)};
    double scale = cos(s->result.lat * 0.017453292519943295);
    s->radius = 0;
    for (int i=0; i<5; ++i) {
        double metres = 111320 * hypot(s->points[i].lat - s->result.lat,
                                      (s->points[i].lon - s->result.lon) * scale);
        s->radius = fmax(s->radius, metres);
    }
    s->ready = s->radius <= 10;
}
