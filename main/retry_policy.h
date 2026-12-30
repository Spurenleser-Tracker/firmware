#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    unsigned failures;
    unsigned link_failures;
    uint64_t next_us;
    bool fast_retry_used;
} retry_policy_t;

bool retry_after_recovery(retry_policy_t *state,uint64_t now_us);
bool retry_due(const retry_policy_t *state,uint64_t now_us);
unsigned retry_failed(retry_policy_t *state,uint64_t now_us,unsigned normal_seconds,bool link_failure);
void retry_succeeded(retry_policy_t *state,uint64_t now_us,unsigned normal_seconds);
unsigned retry_recovery_stage(const retry_policy_t *state);
uint64_t retry_after_sleep(const retry_policy_t *state,uint64_t now_us,uint64_t sleep_us);
