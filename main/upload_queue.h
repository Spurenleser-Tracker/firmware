#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#define UPLOAD_BODY_SIZE 8192
#define UPLOAD_BATCH 16
typedef struct {
    char body[UPLOAD_BODY_SIZE];
    size_t used;
    unsigned count;
    uint64_t position;
    long offset;
    char ack_path[180];
    bool sd;
} upload_batch_t;
typedef struct {
    unsigned pending_records;
    uint64_t pending_bytes;
    bool truncated;
} upload_queue_stats_t;
bool upload_queue_read(const char *server,upload_batch_t *batch);
bool upload_queue_ack(const upload_batch_t *batch);
bool upload_queue_stats(const char *server,unsigned limit,upload_queue_stats_t *out);
