#pragma once
#include "gnss_fields.h"
#include "modem.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static inline bool fix_number(const char *s,double *v)
{
    char *end;
    *v=strtod(s,&end);
    return end!=s && !*end && isfinite(*v);
}

static inline bool a7670_fix(char *line,tracker_fix_t *fix)
{
    char *f[20];
    if(gnss_split_fields(line,f,20)<17 || strcmp(f[0],"3"))return false;
    tracker_fix_t next={.course=-1};
    if(!fix_number(f[5],&next.latitude) || next.latitude<0 || next.latitude>90 ||
       !fix_number(f[7],&next.longitude) || next.longitude<0 || next.longitude>180 ||
       !fix_number(f[15],&next.hdop) || next.hdop<=0 || next.hdop>99.9)return false;
    if(!strcmp(f[6],"S"))next.latitude=-next.latitude;
    else if(strcmp(f[6],"N"))return false;
    if(!strcmp(f[8],"W"))next.longitude=-next.longitude;
    else if(strcmp(f[8],"E"))return false;
    if(*f[12] && (!fix_number(f[12],&next.speed_kmh) || next.speed_kmh<0))return false;
    next.speed_kmh*=1.852;
    if(*f[13] && (!fix_number(f[13],&next.course) || next.course<0 || next.course>=360))next.course=-1;
    const char *date=f[9],*utc=f[10],*digits="0123456789";
    if(strlen(date)!=6 || strspn(date,digits)!=6 || strspn(utc,digits)!=6)return false;
    int day=atoi(date)/10000,month=atoi(date)/100%100,year=atoi(date)%100,t=atoi(utc);
    static const int days[]={0,31,28,31,30,31,30,31,31,30,31,30,31};
    if(year<25 || month<1 || month>12 || day<1 || day>days[month]+(month==2 && year%4==0) ||
       t>=240000 || t/100%100>=60 || t%100>=60)return false;
    char ms[]="000";
    if(utc[6]) {
        size_t n=strspn(utc+7,digits);
        if(utc[6]!='.' || !n || n>3 || utc[7+n])return false;
        memcpy(ms,utc+7,n);
    }
    snprintf(next.utc,sizeof(next.utc),"20%.2s%.2s%.2s%.6s.%s",date+4,date+2,date,utc,ms);
    *fix=next;
    return true;
}
