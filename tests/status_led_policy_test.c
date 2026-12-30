#include "status_led_policy.h"
#include "power_policy.h"
#include <assert.h>
#include <stdio.h>

static void expect(status_led_state_t *s,uint64_t now,unsigned r,unsigned g,unsigned b)
{
    status_led_rgb_t color=status_led_color(s,now);
    assert(color.red==r && color.green==g && color.blue==b);
}
int main(void)
{
    status_led_state_t s={.cold_start=true,.battery_power=true,.battery_percent=80};
    expect(&s,0,10,10,10);
    expect(&s,150,0,0,10);
    expect(&s,179999,0,0,10);
    expect(&s,180200,0,0,0);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,false,179999<STATUS_LED_STARTUP_MS,179999000,power_interval(POWER_SOURCE_BATTERY,80))==POWER_CYCLE_WAIT);
    assert(power_cycle_action(POWER_SOURCE_BATTERY,false,180000<STATUS_LED_STARTUP_MS,180000000,power_interval(POWER_SOURCE_BATTERY,80))==POWER_CYCLE_SLEEP);
    s.cold_start=false;
    expect(&s,200,0,0,0);
    expect(&s,3000,0,0,10);
    s.external_power=true;s.battery_power=false;
    expect(&s,180200,0,0,10);
    s.flags=STATUS_LED_NETWORK;
    expect(&s,180200,10,10,0);
    s.flags|=STATUS_LED_FIX;s.fix_ms=180200;
    expect(&s,180200,0,10,0);
    expect(&s,300199,0,10,0);
    expect(&s,300200,10,10,0);
    s.external_power=false;s.battery_power=true;s.fix_ms=200000;
    expect(&s,200000,0,10,0);
    expect(&s,200150,0,0,0);
    s.flags|=STATUS_LED_OFFLINE;
    expect(&s,200000,10,3,0);
    expect(&s,200150,0,0,0);
    expect(&s,200300,10,3,0);
    expect(&s,200450,0,0,0);
    s.ack_until_ms=201000+STATUS_LED_ACK_MS;
    expect(&s,201000,0,10,0);
    expect(&s,201150,0,0,0);
    expect(&s,201300,0,10,0);
    expect(&s,201450,0,0,0);
    s.external_power=true;
    expect(&s,201000,0,0,0);
    expect(&s,201150,0,10,0);
    expect(&s,201300,0,0,0);
    expect(&s,201450,0,10,0);
    expect(&s,201600,10,3,0);
    s.flags|=STATUS_LED_BLUETOOTH;
    expect(&s,201000,0,10,10);
    s.external_power=false;s.battery_percent=49;
    expect(&s,210000,10,0,0);
    expect(&s,210150,0,0,0);
    s.battery_percent=50;
    expect(&s,210000,0,10,10);
    s.battery_percent=-1;
    expect(&s,210000,0,10,10);
    s.battery_percent=49;s.battery_power=false;s.external_power=true;
    expect(&s,210000,0,10,10);
    s.flags|=STATUS_LED_OTA;
    expect(&s,208000,1,0,1);
    expect(&s,208800,10,0,10);
    expect(&s,209600,1,0,1);
    unsigned faults[]={STATUS_LED_MODEM_ERROR,STATUS_LED_STORAGE_ERROR,STATUS_LED_BLE_ERROR,STATUS_LED_OTA_ERROR,STATUS_LED_UPLOAD_ERROR};
    for(unsigned i=0;i<sizeof(faults)/sizeof(faults[0]);i++) {
        s.flags|=faults[i];
        expect(&s,210000,10,0,0);
        expect(&s,210150,0,0,0);
        expect(&s,210300,10,0,0);
        expect(&s,210450,0,0,0);
        expect(&s,210600,10,0,0);
        expect(&s,210750,0,0,0);
        s.flags&=~faults[i];
    }
    s.sleeping=true;
    expect(&s,208800,0,0,0);
    puts("PASS: LED startup/sleep deadlines, USB/battery, stale GNSS, acknowledgements and status priorities");
}
