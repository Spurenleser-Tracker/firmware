#include "telemetry.h"
#include "telemetry.pb-c.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

static void add(upload_batch_t *batch,unsigned seq,unsigned boot,const char *utc,bool fix)
{
    size_t left=sizeof(batch->body)-batch->used;
    int n=snprintf(batch->body+batch->used,left,
        "{\"v\":1,\"device\":\"000000000001\",\"boot\":\"%032x\",\"seq\":%u,\"uptime_ms\":%u,\"utc\":%s,%s}",
        boot,seq,325000+seq*10000,utc,fix?
        "\"source\":\"gnss\",\"type\":\"position\",\"data\":{\"latitude\":-52.229676,\"longitude\":21.012229,\"speed_kmh\":48.500,\"valid\":true,\"battery_mv\":3950,\"battery_percent\":78,\"cycle_seconds\":10,\"power_source\":\"battery\",\"tracking_mode\":\"moving\",\"send_seconds\":60,\"hdop\":1.2,\"course\":135,\"stay_fixes\":0,\"live\":true}":
        seq==2?
        "\"source\":\"device\",\"type\":\"battery\",\"data\":{\"battery_mv\":3900,\"battery_percent\":71,\"cycle_seconds\":60,\"send_seconds\":180,\"tracking_mode\":\"energy_save\",\"power_source\":\"external\",\"fix\":false}":
        "\"source\":\"device\",\"type\":\"boot\",\"data\":{\"reason\":\"reset\"}");
    assert(n>0 && (size_t)n<left);
    batch->used+=n+1;
    batch->count++;
}

int main(void)
{
    uint8_t digest[32];
    upload_batch_t batch={0};
    add(&batch,0,1,"null",false);
    add(&batch,1,1,"\"20261217123045.123\"",true);
    add(&batch,2,1,"\"2026-12-17T12:30:46Z\"",false);
    add(&batch,0,2,"\"20261217123035.000\"",true);
    assert(telemetry_encode(&batch,digest));
    Spur__Batch *decoded=spur__batch__unpack(NULL,batch.used,(uint8_t *)batch.body);
    assert(decoded && decoded->n_events==4 && decoded->has_base_ms);
    assert(decoded->events[1]->position->latitude_e6==-52229676);
    assert(decoded->events[3]->offset_ms==-10123 && decoded->events[3]->boot_override);
    spur__batch__free_unpacked(decoded,NULL);
    FILE *fixture=fopen("build/telemetry.hex","w");
    assert(fixture);
    for(size_t i=0;i<batch.used;i++)fprintf(fixture,"%02x",(unsigned char)batch.body[i]);
    fprintf(fixture,"\n");
    assert(fclose(fixture)==0);
    memset(&batch,0,sizeof(batch));
    for(unsigned i=0;i<16;i++) {
        char utc[24];
        snprintf(utc,sizeof(utc),"\"2026121712%02u%02u.000\"",i/6,i%6*10);
        add(&batch,i,1,utc,true);
    }
    size_t json=batch.used+strlen("{\"events\":[]}")-1;
    assert(telemetry_encode(&batch,digest));
    assert(batch.used<json/5);
    printf("16 GPS fixes: %zu JSON bytes, %zu protobuf bytes\n",json,batch.used);
    batch.used=0;
    assert(!telemetry_encode(&batch,digest));
}
