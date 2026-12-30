#include "cmux_frame.h"
#include <assert.h>
#include <stdio.h>
static unsigned count;
static unsigned channel;
static size_t size;
static uint8_t sample[MUX_RX_SIZE];
static void capture(unsigned ch,uint8_t control,uint8_t *buf,size_t n)
{
    assert(control==MUX_UIH && ch==channel && n==size && !memcmp(buf,sample,n));
    count++;
}
int main(void)
{
    mux_parser_t rx={0};
    uint8_t frame[MUX_RX_SIZE+7];
    const uint8_t sabm[]={0xf9,3,0x3f,1,0x1c,0xf9};
    assert(mux_encode(frame,0,MUX_SABM,NULL,0)==sizeof(sabm));
    assert(!memcmp(frame,sabm,sizeof(sabm)));
    assert(!mux_encode(frame,1,MUX_UIH,sample,128));
    for(unsigned i=0;i<sizeof(sample);i++)sample[i]=i%3==0?MUX_FLAG:i;
    for(size=1;size<=127;size++) {
        channel=(size&1)+1;
        size_t n=mux_encode(frame,channel,MUX_UIH,sample,size);
        for(size_t i=0;i<n;i++)mux_byte(&rx,frame[i],capture);
        assert(count==size);
        frame[n-2]^=1;
        for(size_t i=0;i<n;i++)mux_byte(&rx,frame[i],capture);
        assert(count==size);
    }
    size=1500;channel=1;
    frame[0]=MUX_FLAG;frame[1]=7;frame[2]=MUX_UIH;frame[3]=(size&127)<<1;frame[4]=size>>7;
    memcpy(frame+5,sample,size);frame[size+5]=mux_fcs(frame+1,4);frame[size+6]=MUX_FLAG;
    for(size_t i=0;i<size+7;i++)mux_byte(&rx,frame[i],capture);
    assert(count==128);
    puts("PASS: CMUX control FCS, mixed channels, binary flags, corruption, extended length");
}
