#include "status_led.h"
void status_led_set(status_led_flag_t flag, bool enabled) {(void)flag;(void)enabled;}
#include "modem.h"
#include "runtime.h"
#include "cellular.h"
#include "driver/uart.h"
#include <assert.h>
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
static int cnmp=38,cmnb=1,last_dial_mode;
static unsigned network_writes,dials;
static const char *eps_reply="\r\n+CEREG: 0,0\r\nOK\r\n";
static const char *gprs_reply="\r\n+CGREG: 0,1\r\nOK\r\n";
static bool fail_network_mode,fail_apn,fail_dial,late_dial;
static const char *clock_reply="\r\n+CCLK: \"26/12/07,13:00:00+04\"\r\nOK\r\n";
static const char *gsm_radio="\r\n+CPSI: GSM,Online,001-01,private-cell-info\r\nOK\r\n";
static const char *lte_radio="\r\n+CPSI: LTE CAT-M1,Online,001-01,private-cell-info\r\nOK\r\n";
tracker_config_t runtime_config(void) {tracker_config_t config={0};strcpy(config.apn,"test.apn");return config;}
static bool persist_sms=true;static unsigned stored_sms;
bool modem_store_sms(const char *pdu){stored_sms++;return persist_sms && pdu && *pdu;}
static char logs[65536];
static char sim_number[17];
void runtime_sim_number(const char *number) {snprintf(sim_number,sizeof(sim_number),"%s",number);}

void test_log(const char *tag,const char *format,...)
{
    (void)tag;size_t used=strlen(logs);va_list args;va_start(args,format);
    vsnprintf(logs+used,sizeof(logs)-used,format,args);va_end(args);
    strcat(logs,"\n");
}
static char queue[8192],outgoing[512],command[512];
static size_t read_at,write_at,command_at;
static int64_t now,dial_connect_at;
static bool installed,deleted,submit,fail_send;
static const char *expected="STATUS";
static const char *reply_override;
static const char *gnss_override;
static bool ignore_gnss,fail_delete;
static unsigned baud;
static bool data_mode=true;
static unsigned dtr_hangups,power_pulses;
static bool modem_off,modem_hung;
int gpio_set_level(int pin,int level)
{
    if(pin==25 && level) {data_mode=false;dtr_hangups++;}
    if(pin==4 && level) {
        power_pulses++;
        // PWRKEY toggles power: a hung modem first switches off, the next pulse boots it clean.
        if(modem_off)modem_off=false;
        else {modem_off=true;modem_hung=false;}
    }
    return 0;
}
esp_err_t uart_set_baudrate(int port,unsigned rate){(void)port;baud=rate;return ESP_OK;}
static unsigned handled,sends,probes;
static const char *pdu="00000B912120550521F30008621220210000000C005300540041005400550053";
int64_t esp_timer_get_time(void){return now;}
void vTaskDelay(uint32_t ticks){now+=(int64_t)ticks*1000;}
static void feed(const char *text)
{
    if(read_at==write_at){read_at=0;write_at=0;}
    assert(write_at+strlen(text)<sizeof(queue));strcpy(queue+write_at,text);write_at+=strlen(text);
}
bool uart_is_driver_installed(int port){(void)port;return installed;}
esp_err_t uart_driver_install(int port,int rx,int tx,int len,void *q,int flags)
{(void)port;(void)rx;(void)tx;(void)len;(void)q;(void)flags;installed=true;return 0;}
esp_err_t uart_param_config(int port,const uart_config_t *config){(void)port;assert(config->baud_rate==9600);return 0;}
esp_err_t uart_set_pin(int port,int tx,int rx,int rts,int cts){(void)port;(void)rts;(void)cts;assert(tx==27&&rx==26);return 0;}
static void execute(void)
{
    if(modem_off || modem_hung)return;
    if(!strcmp(command,"AT")) {probes++;if(data_mode || baud!=115200) return;}
    if(!strcmp(command,"AT+CNMP?")){char text[48];snprintf(text,sizeof(text),"\r\n+CNMP: %d\r\nOK\r\n",cnmp);feed(text);}
    else if(!strcmp(command,"AT+CMNB?")){char text[48];snprintf(text,sizeof(text),"\r\n+CMNB: %d\r\nOK\r\n",cmnb);feed(text);}
    else if(!strcmp(command,"AT+CNMP=13") || !strcmp(command,"AT+CNMP=38")) {
        assert(!data_mode);
        network_writes++;
        if(fail_network_mode)feed("\r\nERROR\r\n");
        else {cnmp=atoi(command+8);feed("\r\nOK\r\n");}
    }
    else if(!strcmp(command,"AT+CMNB=3")){network_writes++;cmnb=3;feed("\r\nOK\r\n");}
    else if(!strncmp(command,"AT+CNMP=",8))assert(!"Unexpected network mode");
    else if(!strcmp(command,"AT+CEREG?"))feed(eps_reply);
    else if(!strcmp(command,"AT+CGREG?"))feed(gprs_reply);
    else if(!strcmp(command,"AT+CCLK?"))feed(clock_reply);
    else if(!strcmp(command,"AT+CPSI?"))feed(cnmp==38?lte_radio:gsm_radio);
    else if(!strncmp(command,"AT+CGDCONT=",11) && fail_apn)feed("\r\nERROR\r\n");
    else if(!strcmp(command,"ATD*99***1#")){
        dials++;last_dial_mode=cnmp;
        if(fail_dial)feed("\r\nNO CARRIER\r\n");
        else if(late_dial)dial_connect_at=now+30500000;
        else {data_mode=true;feed("\r\nCONNECT\r\n");}
    }
    else if(!strcmp(command,"AT+CPIN?"))feed("\r\n+CPIN: READY\r\nOK\r\n");
    else if(!strcmp(command,"AT+CNUM"))feed("\r\n+CNUM: \"\",\"12025550123\",145\r\nOK\r\n");
    else if(!strcmp(command,"AT+CPOWD=1"))feed("\r\nNORMAL POWER DOWN\r\n");
    else if(!strcmp(command,"AT+CREG?"))feed("\r\n+CREG: 0,1\r\nOK\r\n");
    else if(!strcmp(command,"AT+CSQ"))feed("\r\n+CSQ: 17,0\r\nOK\r\n");
    else if(!strcmp(command,"AT+CGNSINF") && ignore_gnss)return;
    else if(!strcmp(command,"AT+CMGL=4,1")) {
        if(!deleted){feed("\r\n+CMGL: 0,0,,27\r\n");feed(pdu);feed("\r\n+CMTI: \"SM\",1\r\n");}feed("\r\nOK\r\n");
    } else if(!strcmp(command,"AT+CMGR=0,1")) {
        feed("\r\n+CMGR: 0,,27\r\n+CMTI: \"SM\",1\r\n");feed(pdu);feed("\r\nOK\r\n");
    } else if(!strcmp(command,"AT+CMGD=0")){if(fail_delete)feed("\r\nERROR\r\n");else {deleted=true;feed("\r\nOK\r\n");}}
    else if(!strncmp(command,"AT+CMGS=",8)){submit=true;feed("\r\n> ");}
    else if(!strcmp(command,"AT+CGNSINF"))feed(gnss_override?gnss_override:"\r\n+CMTI: \"SM\",1\r\n+CGNSINF: 1,1,20261202120000.000,52.000000,21.000000,90.0,0.0,0.0,,,,,,,,,,,,\r\nOK\r\n");
    else feed("\r\nOK\r\n");
}
int uart_write_bytes(int port,const void *data,size_t size)
{
    (void)port;const char *bytes=data;
    for(size_t i=0;i<size;i++) {
        if(submit && bytes[i]==26){command[command_at]=0;strcpy(outgoing,command);command_at=0;submit=false;sends++;feed(fail_send?"\r\n+CMS ERROR: 500\r\n":"\r\n+CMGS: 42\r\nOK\r\n");}
        else if(!submit && bytes[i]=='\r'){command[command_at]=0;execute();command_at=0;}
        else {assert(command_at<sizeof(command)-1);command[command_at++]=bytes[i];}
    }
    return (int)size;
}
int uart_read_bytes(int port,void *data,uint32_t size,uint32_t timeout)
{
    (void)port;now+=1000;
    if(dial_connect_at && now>=dial_connect_at) {
        dial_connect_at=0;data_mode=true;feed("\r\nCONNECT\r\n");
    }
    size_t n=write_at-read_at;if(n>7)n=7;if(n>size)n=size;
    if(!n)now+=(int64_t)timeout*1000;
    memcpy(data,queue+read_at,n);read_at+=n;return (int)n;
}
static void handle(const char *phone,const char *text,char *reply,unsigned cap)
{
    assert(!strcmp(phone,"+12025550123"));assert(!strcmp(text,expected));handled++;
    snprintf(reply,cap,"%s",reply_override?reply_override:!strcmp(expected,"STATUS")?"OK setup=1":"secret-response");
}
int main(void)
{
    assert(modem_start()==ESP_OK);assert(probes==3);
    assert(!data_mode && dtr_hangups==1 && power_pulses==0);
    assert(cnmp==13 && cmnb==3 && network_writes==2);
    tracker_fix_t fix;assert(modem_read_fix(&fix));assert(fix.latitude==52 && fix.longitude==21);
    assert(fix.hdop==-1 && fix.course==0);
    gnss_override="\r\n+CGNSINF: 1,1,20261202120030.000,52.000100,21.000000,90.0,4.0,0.0,1,,1.2,1.8,1.4,,12,8,,,,,\r\nOK\r\n";
    assert(modem_read_fix(&fix) && fix.hdop==1.2 && fix.speed_kmh==4.0);
    gnss_override="\r\n+CGNSINF: 1,1,20261202120030.000,52.000100,21.000000,90.0,40.0,123.5,1,,0.8,1.8,1.4,,12,8,,,,,\r\nOK\r\n";
    assert(modem_read_fix(&fix) && fix.course==123.5);
    gnss_override="\r\n+CGNSINF: 1,1,20261202120030.000,52.000100,21.000000,90.0,40.0,,1,,0.8,1.8,1.4,,12,8,,,,,\r\nOK\r\n";
    assert(modem_read_fix(&fix) && fix.course==-1);
    gnss_override="\r\n+CGNSINF: 1,1,20261202120030.000,52.000100,21.000000,90.0,4.0,0.0,1,,nan,1.8,1.4,,12,8,,,,,\r\nOK\r\n";
    assert(!modem_read_fix(&fix));gnss_override=NULL;
    modem_sms_poll(handle);
    assert(!strcmp(sim_number,"+12025550123"));
    bool sim,sms,registered;modem_state(&sim,&sms,&registered);assert(sim&&sms&&registered);
    assert(handled==1 && deleted && sends==1 && strlen(outgoing)>20);
    modem_sms_poll(handle);assert(handled==1 && sends==1);
    assert(strstr(logs,"RX index=0 from=+12025550123 bytes=6 text=STATUS"));
    assert(strstr(logs,"TX submit") && strstr(logs,"text=OK setup=1"));
    assert(strstr(logs,"TX network_accepted") && strstr(logs,"reference=42"));
    deleted=false;expected="AUTH 123456";
    pdu="00000B912120550521F30008621220210000001600410055005400480020003100320033003400350036";
    modem_sms_poll(handle);assert(handled==2 && sends==2);
    assert(strstr(logs,"text=<redacted>"));
    assert(!strstr(logs,"AUTH 123456") && !strstr(logs,"secret-response"));
    deleted=false;expected="STATUS";fail_send=true;
    pdu="00000B912120550521F30008621220210000000C005300540041005400550053";
    modem_sms_poll(handle);assert(handled==3 && sends==3);
    modem_diagnostics_t diagnostics;modem_diagnostics(&diagnostics);
    assert(diagnostics.at_errors==1 && diagnostics.last_error_code==500 && diagnostics.signal_rssi==17);
    assert(strstr(logs,"AT error code=500") && strstr(logs,"TX unconfirmed"));
    char long_reply[201];for(unsigned i=0;i<100;i++) memcpy(long_reply+i*2,"Я",2);long_reply[200]=0;
    reply_override=long_reply;deleted=false;fail_send=false;
    modem_sms_poll(handle);assert(handled==4 && sends==5);
    assert(strstr(logs,"TX part=1/2") && strstr(logs,"TX part=2/2"));
    deleted=false;fail_send=true;
    modem_sms_poll(handle);assert(handled==5 && sends==6);
    pdu="00000B912120550521F30008621220210000000C041F04400438043204350442";
    deleted=false;persist_sms=false;unsigned previous_handled=handled,previous_sends=sends;
    modem_sms_poll(handle);assert(!deleted && stored_sms==1 && handled==previous_handled);
    persist_sms=true;modem_sms_poll(handle);assert(deleted && stored_sms==2 && handled==previous_handled && sends==previous_sends);
    modem_sleep_state_t retained;
    modem_save_sleep(&retained,300);unsigned before=retained.sent;assert(before>0);
    now=0;modem_resume_sleep(&retained);modem_save_sleep(&retained,0);assert(retained.sent==before);
    fail_delete=true;deleted=false;reply_override=NULL;expected="STATUS";
    modem_sms_poll(handle);modem_save_sleep(&retained,0);assert(retained.delete_pending==0);
    fail_delete=false;ignore_gnss=true;
    unsigned timeouts_before=diagnostics.at_timeouts;
    assert(!modem_read_fix(&fix));modem_diagnostics(&diagnostics);assert(diagnostics.at_timeouts>timeouts_before);
    feed("\r\n+CGNSINF: 1,1,20261202120030.000,52.000100,21.000000,90.0,4.0,0.0,,,,,,,,,,,,\r\nOK\r\n");
    assert(modem_recover(1));modem_save_sleep(&retained,0);assert(retained.sent==before && retained.delete_pending==0);
    assert(modem_recover(2));modem_save_sleep(&retained,0);assert(retained.sent==before && retained.delete_pending==0);
    assert(!modem_recover(3));
    assert(network_writes==2);
    assert(strstr(logs,"Radio=GSM state=Online") && !strstr(logs,"private-cell-info"));
    modem_sms_poll(handle);
    setenv("TZ","UTC0",1);tzset();
    time_t network_time;assert(modem_read_time(&network_time));
    struct tm expected_time={.tm_year=126,.tm_mon=11,.tm_mday=7,.tm_hour=12};
    assert(network_time==mktime(&expected_time));
    clock_reply="\r\n+CCLK: \"26/12/07,07:00:00-20\"\r\nOK\r\n";
    assert(modem_read_time(&network_time) && network_time==mktime(&expected_time));
    const char *bad_clocks[]={"24/12/07,13:00:00+04","26/02/30,13:00:00+04","26/12/07,24:00:00+04","26/12/07,13:00:00+99","26/12/07,13:00:00","26/12/07,13:00:00x04"};
    char invalid_clock[100];
    for(unsigned i=0;i<sizeof(bad_clocks)/sizeof(bad_clocks[0]);i++) {
        snprintf(invalid_clock,sizeof(invalid_clock),"\r\n+CCLK: \"%s\"\r\nOK\r\n",bad_clocks[i]);
        clock_reply=invalid_clock;assert(!modem_read_time(&network_time));
    }
    clock_reply="\r\n+CCLK: \"26/12/07,13:00:00+04\"junk\r\nOK\r\n";
    assert(!modem_read_time(&network_time));
    clock_reply="\r\n+CCLK: \"26/12/07,13:00:00+04\r\nOK\r\n";
    assert(!modem_read_time(&network_time));
    tracker_config_t config=runtime_config();
    unsigned initial_network_writes=network_writes;
    assert(modem_data_begin(&config,false) && last_dial_mode==13 && cnmp==13);
    modem_data_end();assert(cnmp==13 && network_writes==initial_network_writes);

    gprs_reply="\r\n+CGREG: 0,5\r\nOK\r\n";
    unsigned previous_dials=dials;
    assert(!modem_data_begin(&config,false) && dials==previous_dials);
    assert(cnmp==13 && network_writes==initial_network_writes);
    config.roaming=true;
    assert(modem_data_begin(&config,false) && last_dial_mode==13);
    modem_data_end();assert(cnmp==13 && network_writes==initial_network_writes);
    config.roaming=false;

    eps_reply="\r\n+CEREG: 0,1\r\nOK\r\n";
    assert(modem_data_begin(&config,true) && last_dial_mode==38 && cnmp==38);
    modem_data_end();assert(cnmp==13 && !data_mode);

    eps_reply="\r\n+CEREG: 5\r\n+CEREG: 2,5,\"ABCD\",\"12345678\",7\r\nOK\r\n";
    gprs_reply="\r\n+CGREG: 0,1\r\nOK\r\n";
    assert(modem_data_begin(&config,true) && last_dial_mode==13);
    modem_data_end();assert(cnmp==13);
    config.roaming=true;
    assert(modem_data_begin(&config,true) && last_dial_mode==38);
    modem_data_end();assert(cnmp==13);

    config.roaming=false;
    lte_radio="\r\n+CPSI: NO SERVICE,Online\r\nOK\r\n";
    int64_t started=now;
    assert(modem_data_begin(&config,true) && last_dial_mode==13);
    assert(now-started>=45000000 && now-started<55000000);
    modem_data_end();assert(cnmp==13);

    gprs_reply="\r\n+CGREG: 0,5\r\nOK\r\n";
    previous_dials=dials;
    assert(!modem_data_begin(&config,true) && dials==previous_dials && cnmp==13);
    config.roaming=true;
    assert(modem_data_begin(&config,true) && last_dial_mode==13);
    modem_data_end();assert(cnmp==13);

    config.roaming=false;
    lte_radio="\r\n+CPSI: LTE NB-IOT,Online,001-01,private-cell-info\r\nOK\r\n";
    gprs_reply="\r\n+CGREG: 0,3\r\nOK\r\n";
    eps_reply="\r\n+CEREG: 1\r\nOK\r\n";
    previous_dials=dials;
    assert(!modem_data_begin(&config,true) && dials==previous_dials && cnmp==13);
    eps_reply="\r\n+CEREG: 0,6\r\nOK\r\n";
    assert(!modem_data_begin(&config,true) && dials==previous_dials && cnmp==13);
    eps_reply="\r\nERROR\r\n";
    assert(!modem_data_begin(&config,true) && dials==previous_dials && cnmp==13);
    eps_reply="\r\n+CEREG: 0,1\r\nOK\r\n";
    assert(modem_data_begin(&config,true) && last_dial_mode==38);
    modem_data_end();assert(cnmp==13);

    fail_dial=true;
    assert(!modem_data_begin(&config,true) && cnmp==13 && !data_mode);
    fail_dial=false;
    late_dial=true;
    assert(!modem_data_begin(&config,true) && cnmp==13 && !data_mode && !dial_connect_at);
    late_dial=false;
    fail_apn=true;assert(modem_start()==ESP_OK);modem_sms_poll(handle);
    unsigned previous_network_writes=network_writes;
    assert(!modem_data_begin(&config,true) && cnmp==13 && network_writes==previous_network_writes);
    fail_apn=false;
    cnmp=38;fail_network_mode=true;
    assert(modem_start()==ESP_FAIL);
    fail_network_mode=false;assert(modem_start()==ESP_OK && cnmp==13);

    fail_delete=false;
    const char *onboarding[]={"IDENTIFY","GET CLAIM"};
    char onboarding_pdu[256];
    fail_send=false;now+=3600LL*1000000;logs[0]=0;
    for(unsigned i=0;i<2;i++) {
        expected=onboarding[i];deleted=false;
        snprintf(onboarding_pdu,sizeof(onboarding_pdu),"00000B912120550521F3000862122021000000%02X",(unsigned)strlen(expected)*2);
        for(unsigned j=0;j<strlen(expected);j++)snprintf(onboarding_pdu+strlen(onboarding_pdu),5,"00%02X",(unsigned char)expected[j]);
        pdu=onboarding_pdu;reply_override="OK id=121212121212 claim=claim_0123456789abcdef0123456789abcdef";
        previous_handled=handled;previous_sends=sends;
        modem_sms_poll(handle);assert(handled==previous_handled+1 && sends==previous_sends+1 && deleted);
    }
    assert(!strstr(logs,"claim_0123456789abcdef") && strstr(logs,"text=<redacted>"));
    // ESP32 brownout leaves the modem powered but unresponsive.
    unsigned previous_pulses=power_pulses;modem_hung=true;
    assert(modem_start()==ESP_OK && power_pulses==previous_pulses+2 && !modem_off);
    assert(modem_power_off());modem_state(&sim,&sms,&registered);assert(!sim && !sms && !registered);
    puts("PASS: fragmented UART, diagnostics, staged recovery, SMS retention, GNSS, modem clock, LTE and GSM data policy");
}
