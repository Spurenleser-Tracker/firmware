#include "retry_policy.h"

bool retry_after_recovery(retry_policy_t *state,uint64_t now_us)
{
    if(!state->link_failures || state->fast_retry_used)return false;
    state->fast_retry_used=true;
    state->next_us=now_us+5000000;
    return true;
}
bool retry_due(const retry_policy_t *state,uint64_t now_us) {return now_us>=state->next_us;}
unsigned retry_failed(retry_policy_t *state,uint64_t now_us,unsigned normal_seconds,bool link_failure)
{
    if(state->failures<32)state->failures++;
    if(link_failure) {if(state->link_failures<32)state->link_failures++;}
    else state->link_failures=0;
    unsigned seconds=normal_seconds<120?120:normal_seconds;
    for(unsigned i=1;i<state->failures && seconds<1800;i++)seconds*=2;
    if(seconds>1800)seconds=1800;
    state->next_us=now_us+(uint64_t)seconds*1000000;
    return seconds;
}
void retry_succeeded(retry_policy_t *state,uint64_t now_us,unsigned normal_seconds)
{
    state->failures=0;state->link_failures=0;state->fast_retry_used=false;
    state->next_us=now_us+(uint64_t)normal_seconds*1000000;
}
unsigned retry_recovery_stage(const retry_policy_t *state)
{
    return state->link_failures>=3?2:state->link_failures==2?1:0;
}
uint64_t retry_after_sleep(const retry_policy_t *state,uint64_t now_us,uint64_t sleep_us)
{
    if(state->next_us<=now_us)return 0;
    uint64_t left=state->next_us-now_us;
    return left>sleep_us?left-sleep_us:0;
}
