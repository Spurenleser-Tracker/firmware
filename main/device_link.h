#pragma once
#include "telemetry.h"
#include "tracker.h"

typedef struct {
    char id[25],text[TRACKER_COMMAND_SIZE];
} device_command_t;

enum { LINK_IO=-1, LINK_INVALID=-2, LINK_MEMORY=-3 };

int device_sync(const char *server,const char *token,const upload_batch_t *batch,
                const uint8_t *digest,device_command_t *poll);
int device_result(const char *server,const char *token,const char *id,const char *result);
