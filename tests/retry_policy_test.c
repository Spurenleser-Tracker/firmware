#include "retry_policy.h"
#include <assert.h>
#include <stdio.h>
int main(void)
{
    retry_policy_t state={0};assert(retry_due(&state,0));
    const unsigned delays[]={120,240,480,960,1800,1800};
    uint64_t now=0;
    for(unsigned i=0;i<6;i++) {
        assert(retry_failed(&state,now,120,true)==delays[i]);
        assert(!retry_due(&state,state.next_us-1));assert(retry_due(&state,state.next_us));
        assert(retry_recovery_stage(&state)==(i==0?0:i==1?1:2));now=state.next_us;
    }
    retry_succeeded(&state,now,120);assert(!state.failures && !state.link_failures);
    assert(retry_recovery_stage(&state)==0);
    assert(retry_failed(&state,now,900,false)==900 && retry_recovery_stage(&state)==0);
    assert(retry_failed(&state,now,900,false)==1800 && retry_recovery_stage(&state)==0);
    assert(retry_after_sleep(&state,now,900000000)==900000000);
    assert(retry_after_sleep(&state,now,1800000000)==0);
    assert(retry_after_sleep(&state,state.next_us+1,1)==0);
    retry_succeeded(&state,0,120);assert(retry_after_sleep(&state,20000000,300000000)==0);
    retry_succeeded(&state,0,30);
    assert(!retry_after_recovery(&state,0));
    assert(retry_failed(&state,895000000,30,true)==120);
    assert(retry_failed(&state,1019000000,30,true)==240);
    assert(retry_failed(&state,1261000000,30,true)==480);
    assert(retry_after_recovery(&state,1286000000));
    assert(!retry_due(&state,1290999999) && retry_due(&state,1291000000));
    assert(retry_failed(&state,1291000000,30,true)==960);
    assert(!retry_after_recovery(&state,1292000000) && !retry_due(&state,1297000000));
    retry_succeeded(&state,0,30);
    assert(!state.fast_retry_used);
    puts("PASS: retry backoff, cap, server/link distinction, success reset and deep-sleep deadline");
}
