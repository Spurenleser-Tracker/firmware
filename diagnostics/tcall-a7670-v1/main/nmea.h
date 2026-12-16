#pragma once
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    unsigned gga, rmc, fixes;
} nmea_stats_t;

static bool valid_sentence(const char *line)
{
    if (*line != '$') return false;
    const char *end = strchr(line, '*');
    if (!end || end - line < 7 || strlen(end + 1) != 2) return false;
    unsigned checksum = 0;
    for (const char *p = line + 1; p < end; ++p) checksum ^= (unsigned char)*p;
    char hex[3];
    snprintf(hex, sizeof(hex), "%02X", checksum);
    return !strcmp(hex, end + 1);
}

static void record_position(char *sentence, nmea_stats_t *stats)
{
    char *fields[9];
    for (unsigned i = 0; i < 9; ++i) {
        fields[i] = strsep(&sentence, ",");
        if (!fields[i]) return;
    }
    bool valid;
    int lat;
    if (!strcmp(fields[0] + 3, "GGA")) {
        ++stats->gga;
        valid = atoi(fields[6]) >= 1 && atoi(fields[6]) <= 5;
        lat = 2;
    } else if (!strcmp(fields[0] + 3, "RMC")) {
        ++stats->rmc;
        valid = !strcmp(fields[2], "A");
        lat = 3;
    } else {
        return;
    }
    if (valid && *fields[lat] && *fields[lat+2] &&
        (!strcmp(fields[lat+1], "N") || !strcmp(fields[lat+1], "S")) &&
        (!strcmp(fields[lat+3], "E") || !strcmp(fields[lat+3], "W"))) ++stats->fixes;
}
