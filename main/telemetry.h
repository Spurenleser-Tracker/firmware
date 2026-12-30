#pragma once
#include "upload_queue.h"

#define TELEMETRY_ACK_SIZE 32

bool telemetry_encode(upload_batch_t *batch,uint8_t digest[TELEMETRY_ACK_SIZE]);
