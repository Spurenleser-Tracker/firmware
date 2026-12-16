#include "status_led_policy.h"

static bool pulse(uint64_t ms, unsigned period, unsigned count)
{
    unsigned phase=ms%period;
    return phase<count*300 && phase%300<150;
}

#define LEVEL 10

status_led_rgb_t status_led_color(const status_led_state_t *s, uint64_t now)
{
    const status_led_rgb_t off={0}, red={LEVEL,0,0}, green={0,LEVEL,0};
    if(s->sleeping)return off;
    uint64_t elapsed=now-s->started_ms;
    unsigned errors=STATUS_LED_MODEM_ERROR|STATUS_LED_STORAGE_ERROR|STATUS_LED_BLE_ERROR|STATUS_LED_OTA_ERROR|STATUS_LED_UPLOAD_ERROR;
    if(s->flags&errors)return pulse(elapsed,3000,3)?red:off;
    if(s->flags&STATUS_LED_OTA) {
        unsigned phase=elapsed%1600;
        unsigned level=1+(phase<800?phase:1600-phase)*(LEVEL-1)/800;
        return (status_led_rgb_t){level,0,level};
    }
    if(s->cold_start && elapsed<150)return (status_led_rgb_t){LEVEL,LEVEL,LEVEL};
    bool continuous=s->external_power || (s->cold_start && elapsed<STATUS_LED_STARTUP_MS);
    bool low=s->battery_power && s->battery_percent>=0 && s->battery_percent<50;
    if(low)return continuous || pulse(elapsed,15000,1)?red:off;
    if(s->flags&STATUS_LED_BLUETOOTH)
        return continuous || pulse(elapsed,3000,1)?(status_led_rgb_t){0,LEVEL,LEVEL}:off;
    if(now<s->ack_until_ms) {
        uint64_t phase=STATUS_LED_ACK_MS-(s->ack_until_ms-now);
        bool on=phase%300<150;
        return (continuous?!on:on)?green:off;
    }
    if(s->flags&STATUS_LED_OFFLINE)
        return continuous || pulse(elapsed,10000,2)?(status_led_rgb_t){LEVEL,3,0}:off;
    if(!(s->flags&STATUS_LED_NETWORK))
        return continuous || pulse(elapsed,3000,1)?(status_led_rgb_t){0,0,LEVEL}:off;
    if(!(s->flags&STATUS_LED_FIX) || now-s->fix_ms>=120000)
        return continuous || pulse(elapsed,3000,1)?(status_led_rgb_t){LEVEL,LEVEL,0}:off;
    return continuous || pulse(elapsed,10000,1)?green:off;
}
