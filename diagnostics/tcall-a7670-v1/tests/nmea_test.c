#include <stdio.h>
#include <assert.h>
#include "../main/settle.h"

static void sample(settle_t *s, int second, double lat, double hdop, double speed)
{
    char line[160];
    snprintf(line, sizeof(line), "3,13,,01,00,%.7f,S,21.0,W,151226,1200%02d.00,120,%.2f,,3,%.2f,2", lat, second, speed, hdop);
    settle_sample(s, line);
}

#include "../main/nmea.h"

static void feed(nmea_stats_t *stats, const char *body)
{
    char line[128];
    unsigned sum = 0;
    for (const char *p = body; *p; ++p) sum ^= (unsigned char)*p;
    snprintf(line, sizeof(line), "$%s*%02X", body, sum);
    assert(valid_sentence(line));
    record_position(line, stats);
}

int main(void)
{
    settle_t s = {0};
    sample(&s, 1, 52, 2, 0);
    sample(&s, 1, 52, 2, 0);
    assert(s.count == 1);
    sample(&s, 2, 52, 2.01, 0);
    assert(!s.count);
    sample(&s, 3, 52, 1, 0);
    sample(&s, 4, 52, 1, 3);
    assert(!s.count);
    sample(&s, 5, 52, 1, 0);
    sample(&s, 15, 52.01, 1, 0);
    assert(s.count == 1);
    for (int i=16; i<=19; ++i) sample(&s, i, 52, 2, 0);
    assert(!s.ready && s.radius > 1000);
    sample(&s, 20, 52.00005, 2, 0);
    assert(s.ready && s.radius < 6 && s.result.lat == -52 && s.result.lon == -21);
    nmea_stats_t stats = {0};
    assert(!valid_sentence("$GPGSV,1,1,00,0*FF"));
    assert(valid_sentence("$GPGSV,1,1,00,0*65"));
    feed(&stats, "GNGGA,120000,,,,,0,00,99.9,,,,,,");
    feed(&stats, "GPRMC,120000,V,,,,,,,010100,,,N");
    feed(&stats, "GNGGA,120000,,,,,1,08,1.0,,,,,,");
    assert(stats.fixes == 0);
    feed(&stats, "GPGGA,120000,0100.0,N,00100.0,E,1,08,1.0,0,M,0,M,,");
    feed(&stats, "GNRMC,120000,A,0100.0,S,00100.0,W,0,0,010100,,,A");
    assert(stats.fixes == 2 && stats.gga == 3 && stats.rmc == 2);
}
