#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

// GSM 07.10 basic option. UIH protects the header only. Payload can contain 0xf9.
enum { MUX_FLAG=0xf9, MUX_UIH=0xef, MUX_UA=0x73, MUX_SABM=0x3f, MUX_DISC=0x53,
       MUX_TX_SIZE=127, MUX_RX_SIZE=1500 };
typedef struct {
    uint8_t bytes[MUX_RX_SIZE+7];
    size_t used,expected;
} mux_parser_t;

static inline uint8_t mux_fcs(const uint8_t *p,size_t n)
{
    uint8_t f=255;
    while(n--) {
        f^=*p++;
        for(int i=0;i<8;i++)f=(f>>1)^((f&1)?0xe0:0);
    }
    return (uint8_t)~f;
}
static inline size_t mux_encode(uint8_t *out,unsigned dlci,uint8_t control,const void *data,size_t len)
{
    if(len>MUX_TX_SIZE || dlci>2)return 0;
    out[0]=MUX_FLAG;out[1]=(dlci<<2)|3;out[2]=control;out[3]=(len<<1)|1;
    if(len)memcpy(out+4,data,len);
    out[4+len]=mux_fcs(out+1,3);out[5+len]=MUX_FLAG;
    return len+6;
}
typedef void (*mux_sink_t)(unsigned channel,uint8_t control,uint8_t *data,size_t len);
static inline void mux_byte(mux_parser_t *p,uint8_t c,mux_sink_t sink)
{
    if(!p->used) {
        if(c==MUX_FLAG)p->bytes[p->used++]=c;
        return;
    }
    if(p->used==1 && c==MUX_FLAG)return;
    if(p->used==1 && !(c&1)){p->used=0;return;}
    uint8_t *b=p->bytes;
    b[p->used++]=c;
    if(p->used<4)return;
    size_t header=(b[3]&1)?4:5;
    if(p->used<header)return;
    if(p->used==header) {
        size_t length=(b[3]>>1)+(header==5?((size_t)b[4]<<7):0);
        if(length>MUX_RX_SIZE){p->used=0;return;}
        p->expected=header+length+2;
        return;
    }
    if(p->used!=p->expected)return;
    if(c==MUX_FLAG && b[p->used-2]==mux_fcs(b+1,header-1))
        sink(b[1]>>2,b[2],b+header,p->used-header-2);
    p->used=c==MUX_FLAG?1:0;
}
