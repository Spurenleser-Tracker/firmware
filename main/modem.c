#include "board.h"
#ifdef TRACKER_TCALL
#include "a7670_fix.h"
#include "nvs.h"
static bool gnss_ready,have_fix,probe_failed;
static int64_t restart_after;
enum { AGPS_SEARCH_S=60, AGPS_RETRY_S=20*60, AGPS_REFRESH_S=60*60 };
static int64_t no_3d_since,agps_check_after;
static unsigned agps_attempts;
static const char *agps_result;
static bool agps_pending;
#endif
#include "status_led.h"
#include "modem.h"
#include "cellular.h"
#include "runtime.h"
#include "gnss_fields.h"
#include <math.h>
#include <stdlib.h>
#include <ctype.h>
#include <limits.h>
#include <strings.h>
#include "driver/uart.h"
#include "driver/gpio.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <stdio.h>
#include "sms_pdu.h"
#include "esp_log.h"

static char response[2048];
static char pdu[513];
static int sms_indices[16];
static unsigned sms_count;
static bool ready_sim, ready_sms, network;
static bool waiting_pdu;
static char line[640];
static size_t line_used;
static bool line_overflow;
static int transaction_result;
static bool saw_prompt;
static bool awaiting_terminal;
static bool powered_down;
static uint64_t budget_until;
static unsigned sent;
static int delete_pending=-1;
static unsigned at_timeouts, at_errors;
static int last_error_code, signal_rssi=-1;
static bool gnss_enabled;
static unsigned hangup_failures;
static char last_timeout[16]="none";
static const char *gnss_state="idle";
static bool serving_lte,serving_gsm;
static int64_t gsm_return_since;

static bool sms_public_text(const char *text)
{
    return !strcasecmp(text,"STATUS") || !strcasecmp(text,"LOC") || !strcasecmp(text,"HELP");
}


static bool sms_known_command(const char *text)
{
    const char *names[]={"STATUS","LOC","HELP","AUTH","LOGOUT","OWNER","PIN","SET","BT","PHONE","GET","UPLOAD","IDENTIFY"};
    while(isspace((unsigned char)*text))text++;
    size_t n=strcspn(text," \t\r\n");
    for(unsigned i=0;i<sizeof(names)/sizeof(names[0]);i++)if(strlen(names[i])==n && !strncasecmp(names[i],text,n))return true;
    return false;
}

static void received_line(void)
{
    line[line_used] = 0;
#ifdef TRACKER_TCALL
    if(!strncmp(line,"+AGPS:",6) || !strncmp(line,"+CAGPS:",7)) {
        if(agps_pending) {
            const char *value=strchr(line,':')+1;
            value+=strspn(value," ");
            agps_result=(!strcasecmp(value,"success.") || !strcasecmp(value,"success"))?"success":"failed";
            agps_pending=false;
        }
        return;
    }
    if(!strncmp(line,"+CGNSSPWR: READY",16)) {gnss_ready=true;return;}
    if(!strncmp(line,"+CGNSSINFO:",11) || !strncmp(line,"+CGNSSPWR:",10) ||
       !strncmp(line,"+CVAUXS:",8) || !strncmp(line,"+CGNSSMODE:",11) ||
       !strncmp(line,"A7670E",6) || !strncmp(line,"+CGMM:",6)) {
        snprintf(response,sizeof(response),"%s",line);
        return;
    }
#endif
    if (!strcmp(line,"NORMAL POWER DOWN")) {powered_down=true;transaction_result=1;}
    else if (!strcmp(line, "OK") || !strncmp(line,"CONNECT",7)) transaction_result = 1;
    else if (!strcmp(line,"NO CARRIER")) transaction_result = -1;
    else if (!strcmp(line, "ERROR") || !strncmp(line, "+CME ERROR:", 11) || !strncmp(line, "+CMS ERROR:", 11)) {
        transaction_result = -1;
        at_errors++;
        bool have_error_code=false;
        if (strncmp(line, "ERROR", 5)) {
            char *end;
            long code = strtol(line + 11, &end, 10);
            if (end != line + 11 && *end == 0 && code >= INT_MIN && code <= INT_MAX) {
                last_error_code = (int)code;
                have_error_code=true;
            }
        }
        if (have_error_code) ESP_LOGW("modem", "AT error code=%d", last_error_code);
        else ESP_LOGW("modem", "AT error");
    }
    else if (!strncmp(line, "+CMGL:", 6)) {
        ESP_LOGI("sms","STORE %s",line);
        int index, status;
        if (sscanf(line, "+CMGL: %d,%d", &index, &status)==2 && index>=0 && status>=0 && status<=1 && sms_count<16)
            sms_indices[sms_count++]=index;
    } else if (!strncmp(line,"+CMTI:",6)) ESP_LOGI("sms","NEW %s",line);
    else if (!strncmp(line, "+CMGR:", 6)) waiting_pdu = true;
    else if (waiting_pdu && line_used && strspn(line,"0123456789ABCDEFabcdef")==line_used) {
        if(line_used<sizeof(pdu)) strcpy(pdu,line);
        waiting_pdu=false;
    } else if (!strncmp(line,"+CNUM:",6) || !strncmp(line,"+CGNSINF:",9) || !strncmp(line,"+CGNSPWR:",9) || !strncmp(line,"+CGNSMOD:",9) || !strncmp(line,"+CPIN:",6) || !strncmp(line,"+CREG:",6) || !strncmp(line,"+CGREG:",7) || !strncmp(line,"+CEREG:",7) || !strncmp(line,"+CNMP:",6) || !strncmp(line,"+CMNB:",6) || !strncmp(line,"+CPSI:",6) || !strncmp(line,"+CCLK:",6) || !strncmp(line,"+CMGS:",6) || !strncmp(line,"+CPMS:",6) || !strncmp(line,"+CSQ:",5)) {
        if(strlen(response)+line_used+2<sizeof(response)) {strcat(response,line);strcat(response,"\n");}
    } else if (!strcmp(line,"SMS Ready") || !strcmp(line,"RDY")) ready_sms=false;
}
#ifdef TRACKER_CMUX
#include "cmux.h"
static unsigned command_channel=MUX_AT;
static bool mux_disabled;
#endif
static int command_write(const void *p,size_t n)
{
#ifdef TRACKER_CMUX
    if(cmux_active())return cmux_write(command_channel,p,n);
#endif
    return uart_write_bytes(UART_NUM_1,p,n);
}
static void receive(unsigned milliseconds)
{
    uint8_t bytes[128];
    int n=
#ifdef TRACKER_CMUX
        cmux_active()?cmux_read(command_channel,bytes,sizeof(bytes),milliseconds):
#endif
        uart_read_bytes(UART_NUM_1,bytes,sizeof(bytes),pdMS_TO_TICKS(milliseconds));
    for(int i=0;i<n;i++) {
        unsigned char c=bytes[i];
        if(c=='>' && line_used==0) saw_prompt=true;
        if(c=='\r') continue;
        if(c=='\n') {
            if(!line_overflow && line_used) received_line();
            line_used=0;line_overflow=false;
        } else if(line_used<sizeof(line)-1) line[line_used++]=(char)c;
        else line_overflow=true;
    }
}
static bool at_timeout(const char *command,unsigned timeout)
{
    // Do not attribute a late terminal response to the next AT command.
    if (awaiting_terminal) {
#ifdef TRACKER_TCALL
        // The original command already drained for two seconds. Let the modem task
        // check liveness instead of blocking every subsequent command for another three.
        if(!transaction_result)receive(10);
        if(!transaction_result)return false;
#else
        int64_t deadline = esp_timer_get_time() + 3000000;
        while (!transaction_result && esp_timer_get_time() < deadline) receive(50);
        if (!transaction_result) {at_timeouts++;return false;}
#endif
        awaiting_terminal = false;
    }
    receive(10);
    transaction_result=0;response[0]=0;pdu[0]=0;waiting_pdu=false;
    command_write(command,strlen(command));
    command_write("\r",1);
    int64_t deadline=esp_timer_get_time()+(int64_t)timeout*1000;
    while(esp_timer_get_time()<deadline && !transaction_result) receive(50);
    if(!transaction_result) {
        // Finish a late response before issuing the next command.
        int64_t drain=esp_timer_get_time()+2000000;
        while(esp_timer_get_time()<drain && !transaction_result) receive(50);
        awaiting_terminal = !transaction_result;
        if (awaiting_terminal) {
            at_timeouts++;
            // Only the AT verb is safe to log. Never include numbers, credentials or payloads.
            size_t n=strspn(command,"ABCDEFGHIJKLMNOPQRSTUVWXYZ+");
            snprintf(last_timeout,sizeof(last_timeout),"%.*s",(int)n,command);
            ESP_LOGW("modem","AT timeout verb=%s",last_timeout);
        }
        return false;
    }
#ifndef TRACKER_TCALL
    if(transaction_result<0 && !strncmp(command,"AT+",3))
        ESP_LOGW("modem","AT rejected verb=%.*s",(int)strspn(command,"ABCDEFGHIJKLMNOPQRSTUVWXYZ+"),command);
#endif
    return transaction_result==1;
}
static bool at(const char *command) {return at_timeout(command,3000);}

static bool registered_status(int status)
{
    return status==1 || status==5;
}

static int registration(const char *command,const char *prefix)
{
    if(!at(command))return -1;
    const char *entry=response;
    int result=-1;
    while((entry=strstr(entry,prefix))) {
        entry+=strlen(prefix);
        int mode,status,used=0;
        if(sscanf(entry," %d,%d%n",&mode,&status,&used)==2
                && mode>=0 && mode<=5 && status>=0 && status<=10
                && (entry[used]==',' || entry[used]=='\n' || entry[used]==0))result=status;
    }
    return result;
}

static int packet_registration(bool log_state)
{
    serving_lte=false;serving_gsm=false;
    if(!at("AT+CPSI?"))return -1;
    const char *entry=strstr(response,"+CPSI:");
    char technology[24],state[24];
    if(!entry || sscanf(entry,"+CPSI: %23[^,],%23[^,\r\n]",technology,state)!=2)return -1;
    if(log_state)ESP_LOGI("modem","Radio=%s state=%s",technology,state);
    if(strcmp(state,"Online"))return -1;
    if(!strcmp(technology,"GSM")) {
        serving_gsm=true;return registration("AT+CGREG?","+CGREG:");
    }
    if(!strcmp(technology,"LTE") || !strcmp(technology,"LTE CAT-M1") || !strcmp(technology,"LTE NB-IOT")) {
        serving_lte=true;return registration("AT+CEREG?","+CEREG:");
    }
    return -1;
}

static bool set_network_mode(const char *query,const char *prefix,int wanted,const char *set)
{
    int current=-1;
    if(!at(query))return false;
    const char *entry=strstr(response,prefix);
    if(entry)sscanf(entry+strlen(prefix)," %d",&current);
    if(current==wanted)return true;
    if(!at_timeout(set,10000) || !at(query))return false;
    entry=strstr(response,prefix);
    return entry && sscanf(entry+strlen(prefix)," %d",&current)==1 && current==wanted;
}

static bool configure_apn(const tracker_config_t *config)
{
    if(!config->apn[0] || strpbrk(config->apn,"\"\\\r\n"))return false;
    char cmd[128];snprintf(cmd,sizeof(cmd),"AT+CGDCONT=1,\"IP\",\"%s\"",config->apn);
    return at(cmd);
}

static bool sms_send_part(const char *phone,const char *text,bool public_text,unsigned reference_id,unsigned part)
{
    char encoded[365],cmd[32];
    int length=sms_encode_part(phone,text,reference_id,part,encoded,sizeof(encoded));
    if(length<0) {ESP_LOGW("sms","TX encode_failed to=%s",phone);return false;}
    ESP_LOGI("sms","TX submit to=%s bytes=%u text=%s",phone,(unsigned)strlen(text),public_text?text:"<redacted>");
    ESP_LOGI("sms","TX part=%u/%d concat_ref=%u",part+1,sms_part_count(text),reference_id);
    snprintf(cmd,sizeof(cmd),"AT+CMGS=%d\r",length);
    saw_prompt=false;transaction_result=0;response[0]=0;
    command_write(cmd,strlen(cmd));
    int64_t deadline=esp_timer_get_time()+5000000;
    while(!saw_prompt && !transaction_result && esp_timer_get_time()<deadline) receive(50);
    if(!saw_prompt) {
        ESP_LOGW("sms","TX prompt_failed to=%s",phone);
        command_write("\x1b",1);
        awaiting_terminal=!transaction_result;
        if(awaiting_terminal) at_timeouts++;
        return false;
    }
    line_used=0;line_overflow=false;transaction_result=0;
    command_write(encoded,strlen(encoded));
    command_write("\x1a",1);
    deadline=esp_timer_get_time()+60000000;
    while(!transaction_result && esp_timer_get_time()<deadline) receive(50);
    awaiting_terminal = !transaction_result;
    if(awaiting_terminal) at_timeouts++;
    bool accepted=transaction_result==1 && strstr(response,"+CMGS:");
    int reference=-1;
    const char *confirmation=strstr(response,"+CMGS:");
    if(confirmation) sscanf(confirmation,"+CMGS: %d",&reference);
    if(accepted) ESP_LOGI("sms","TX network_accepted to=%s reference=%d; handset delivery not confirmed",phone,reference);
    else ESP_LOGW("sms","TX unconfirmed to=%s result=%d; no automatic retry",phone,transaction_result);
    return accepted;
}

static bool sms_send(const char *phone,const char *text,bool public_text)
{
    static unsigned reference;
    unsigned id=(++reference+(unsigned)(esp_timer_get_time()/1000))&255;
    int parts=sms_part_count(text);
    if(parts<1) return false;
    for(int part=0;part<parts;part++)
        if(!sms_send_part(phone,text,public_text,id,(unsigned)part)) return false;
    return true;
}

static void set_network(bool registered)
{
    network=registered;
    status_led_set(STATUS_LED_NETWORK,registered);
}

void modem_state(bool *sim,bool *sms,bool *registered)
{
    *sim=ready_sim;*sms=ready_sms;*registered=network;
}

void modem_diagnostics(modem_diagnostics_t *out)
{
    *out=(modem_diagnostics_t){.at_timeouts=at_timeouts,.at_errors=at_errors,
        .last_error_code=last_error_code,.signal_rssi=signal_rssi,
        .hangup_failures=hangup_failures,.gnss_state=gnss_state};
    memcpy(out->last_timeout,last_timeout,sizeof(out->last_timeout));
#ifdef TRACKER_TCALL
    out->agps_attempts=agps_attempts;
    out->agps_result=agps_result;
#endif
}

void modem_sms_poll(sms_command_fn handler)
{
    static uint64_t next_state_log;
    char cmd[40];
    if(delete_pending>=0) {
        snprintf(cmd,sizeof(cmd),"AT+CMGD=%d",delete_pending);
        if(!at(cmd)) return;
        delete_pending=-1;
    }
    ready_sim=at("AT+CPIN?") && strstr(response,"+CPIN: READY");
    uint64_t state_now=esp_timer_get_time()/1000000;
    bool log_state=state_now>=next_state_log;
    if(log_state) {
        next_state_log=state_now+30;
        ESP_LOGI("modem","SIM ready=%u CPIN=%s",ready_sim,response[0]?response:"unavailable");
    }
    status_led_set(STATUS_LED_MODEM_ERROR,!ready_sim);
    if(!ready_sim) {set_network(false);ready_sms=false;runtime_sim_number("");return;}
    if(log_state) {
        char number[17]="";
        if(at("AT+CNUM")) {
            const char *comma=strchr(response,',');
            int type=0;
            if(comma && sscanf(comma,",\"%16[+0123456789]\",%d",number,&type)==2) {
                if(type==145 && number[0]!='+' && strlen(number)<16) {memmove(number+1,number,strlen(number)+1);number[0]='+';}
            } else number[0]=0;
        }
        runtime_sim_number(number);
    }
    int cs=registration("AT+CREG?","+CREG:");
    int packet=packet_registration(log_state);
    set_network(registered_status(packet));
    if(gsm_return_since && serving_gsm && registered_status(cs)) {
        ESP_LOGI("timing","stage=gsm_registration_observed ms=%llu poll_limited=1",
            (unsigned long long)((esp_timer_get_time()-gsm_return_since)/1000));
        gsm_return_since=0;
    }
    if(log_state) {
        ESP_LOGI("modem","Network packet_registered=%u packet_status=%d sms_registration=%d",network,packet,cs);
    }
    if(!ready_sms) {
        ready_sms=at("AT+CMGF=0") && at("AT+CPMS=\"SM\",\"SM\",\"SM\"") && at("AT+CNMI=2,1,0,0,0");
        ESP_LOGI("modem","SMS transport ready=%u",ready_sms);
        if(!ready_sms) return;
    }
    if(log_state) {
        if(at("AT+CPMS?")) ESP_LOGI("sms","MEMORY %s",response[0]?response:"unavailable");
        if(at("AT+CSQ")) {
            int rssi=-1,ber=-1;
            if(sscanf(response,"+CSQ: %d,%d",&rssi,&ber)==2 && rssi>=0 && rssi<=99) signal_rssi=rssi;
            else signal_rssi=-1;
            ESP_LOGI("modem","SIGNAL %s",response[0]?response:"unavailable");
        }
    }
    sms_count=0;
#ifdef TRACKER_TCALL
    if(!at_timeout("AT+CMGL=4",25000)) return;
#else
    if(!at_timeout("AT+CMGL=4,1",25000)) return;
#endif
    for(unsigned i=0;i<sms_count;i++) {
#ifdef TRACKER_TCALL
        snprintf(cmd,sizeof(cmd),"AT+CMGR=%d",sms_indices[i]);
#else
        snprintf(cmd,sizeof(cmd),"AT+CMGR=%d,1",sms_indices[i]);
#endif
        if(!at(cmd)) continue;
        char phone[17],text[161],reply[512];
        bool decoded=sms_decode(pdu,phone,text);
        bool is_command=decoded && sms_known_command(text);
        reply[0]=0;
        if(!is_command && !modem_store_sms(pdu)){ESP_LOGW("sms","Cannot persist incoming SMS; keeping SIM slot");continue;}
        if(is_command) {
            ESP_LOGI("sms","RX index=%d from=%s bytes=%u text=%s",sms_indices[i],phone,
                     (unsigned)strlen(text),sms_public_text(text)?text:"<redacted>");
            handler(phone,text,reply,sizeof(reply));
            if(!reply[0]) ESP_LOGI("sms","RX no_reply index=%d",sms_indices[i]);
        }
        // Do not execute again if deletion fails; retry deleting this slot first.
        delete_pending=sms_indices[i];
        snprintf(cmd,sizeof(cmd),"AT+CMGD=%d",delete_pending);
        bool deleted=at(cmd);
        if(deleted) delete_pending=-1;
        else ESP_LOGW("sms","RX delete_pending index=%d",delete_pending);
        if(decoded && reply[0]) {
            uint64_t now=esp_timer_get_time()/1000000;
            if(now>=budget_until) {budget_until=now+3600;sent=0;}
            int parts=sms_part_count(reply);
            if(parts<1) {strcpy(reply,"ERR RESPONSE_TOO_LONG; use BLE");parts=1;}
            if(sent+(unsigned)parts<=30) {
                sent+=(unsigned)parts;
                if(!sms_send(phone,reply,sms_public_text(text))) ESP_LOGW("modem","SMS send failed or delivery to network unconfirmed");
            } else ESP_LOGW("sms","TX rate_limited to=%s",phone);
        }
        if(!deleted) return;
    }
}

static bool probe_modem(void)
{
#ifdef TRACKER_TCALL
    const int rates[]={MODEM_BAUD};
#else
    const int rates[]={9600,115200,57600,38400,19200};
#endif
    // Only startup probes may abandon stale AT state and try another UART rate.
    for(unsigned i=0;i<sizeof(rates)/sizeof(rates[0]);i++) {
        if(uart_set_baudrate(UART_NUM_1,rates[i])!=ESP_OK) continue;
        for(unsigned attempt=0;attempt<2;attempt++) {
            receive(10);
            line_used=0;line_overflow=false;transaction_result=0;awaiting_terminal=false;
            command_write("AT\r",3);
            int64_t deadline=esp_timer_get_time()+700000;
            while(!transaction_result && esp_timer_get_time()<deadline) receive(50);
            if(transaction_result==1) {
#ifdef TRACKER_TCALL
                probe_failed=false;
#endif
                ESP_LOGI("modem","UART ready baud=%d",rates[i]);
                return true;
            }
            if(!transaction_result) at_timeouts++;
        }
    }
#ifdef TRACKER_TCALL
    probe_failed=true;
#endif
    return false;
}

#ifdef TRACKER_TCALL
bool modem_restart_allowed(void)
{
    return esp_timer_get_time()>=restart_after;
}

// Only called with the UART back in the modem task, never while PPP owns it.
bool modem_silent(void)
{
    if(!awaiting_terminal && !probe_failed)return false;
    if(!modem_restart_allowed())return false;
    receive(50);
    if(awaiting_terminal && transaction_result) {
        awaiting_terminal=false;
        return false;
    }
    return !probe_modem();
}

static bool start_a7670_gnss(void)
{
    no_3d_since=0;
    if(!at("AT+CVAUXS?"))return false;
    if(strstr(response,"+CVAUXS: 0") && !at("AT+CVAUXS=1"))return false;
    if(!at("AT+CGNSSPWR?"))return false;
    if(!strstr(response,"+CGNSSPWR: 1")) {
        gnss_ready=false;
        if(!at_timeout("AT+CGNSSPWR=1,1",5000) && !at_timeout("AT+CGNSSPWR=1",5000))return false;
        int64_t deadline=esp_timer_get_time()+30000000;
        while(!gnss_ready && esp_timer_get_time()<deadline)receive(100);
        if(!gnss_ready)ESP_LOGW("gnss","READY timeout, checking receiver");
    }
    if(!set_network_mode("AT+CGNSSMODE?","+CGNSSMODE:",3,"AT+CGNSSMODE=3"))return false;
    ESP_LOGI("gnss","A7670E GNSS active, mode 3");
    return true;
}

static void assist_a7670(void)
{
    static bool restored;
    int64_t now=esp_timer_get_time();
    if(!no_3d_since)no_3d_since=now;
    if(now-no_3d_since<AGPS_SEARCH_S*1000000LL || now<agps_check_after || !ready_sim || !network)return;
    agps_check_after=now+AGPS_SEARCH_S*1000000LL;
    tracker_config_t config=runtime_config();
    time_t utc=time(NULL);
    if(!config.phones[0][0] || !config.apn[0] || utc<1735689600 || !modem_session_allowed(config.roaming))return;

    nvs_handle_t cache;
    if(nvs_open("diagnostics",NVS_READWRITE,&cache)!=ESP_OK)return;
    if(!restored) {
        uint64_t until=0;
        esp_err_t read=nvs_get_u64(cache,"agps_until",&until);
        if(read!=ESP_OK && read!=ESP_ERR_NVS_NOT_FOUND) {
            nvs_close(cache);
            return;
        }
        restored=true;
        // After boot use monotonic time only. GNSS may correct an inaccurate modem clock.
        if(until>(uint64_t)utc) {
            uint64_t remaining=until-(uint64_t)utc;
            if(remaining>AGPS_REFRESH_S)remaining=AGPS_REFRESH_S;
            agps_check_after=now+(int64_t)remaining*1000000;
            nvs_close(cache);
            return;
        }
    }
    // Reserve the retry interval before using data, even if power is lost during the request.
    if(nvs_set_u64(cache,"agps_until",utc+AGPS_RETRY_S)!=ESP_OK || nvs_commit(cache)!=ESP_OK) {
        nvs_close(cache);
        return;
    }
    agps_attempts++;
    agps_result="unconfirmed";
    agps_pending=true;
    ESP_LOGI("gnss","Requesting A-GPS after %d s without 3D",AGPS_SEARCH_S);
    // OK acknowledges the command. A separate URC confirms the download.
    if(at_timeout("AT+CAGPS",10000)) {
        int64_t deadline=esp_timer_get_time()+20000000;
        while(agps_pending && esp_timer_get_time()<deadline)receive(100);
    } else if(transaction_result<0)agps_result="rejected";
    agps_pending=false;
    bool success=!strcmp(agps_result,"success");
    agps_check_after=now+(success?AGPS_REFRESH_S:AGPS_RETRY_S)*1000000LL;
    if(success && (nvs_set_u64(cache,"agps_until",utc+AGPS_REFRESH_S)!=ESP_OK || nvs_commit(cache)!=ESP_OK))
        ESP_LOGW("gnss","Could not extend A-GPS cooldown");
    nvs_close(cache);
    ESP_LOGI("gnss","A-GPS result=%s",agps_result);
}
#endif

#ifndef TRACKER_TCALL
static unsigned missed_searches;
static int64_t next_gnss_log;

static void sim7000_gnss_start(void)
{
    bool antenna=at("AT+CGPIO=0,48,1,1");
    // GPS, GLONASS, BeiDou and Galileo; firmware that rejects it keeps its own default.
    if(!at("AT+CGNSMOD=1,1,1,1"))ESP_LOGW("modem","GNSS constellation selection rejected");
    if(at("AT+CGNSMOD?"))ESP_LOGI("modem","GNSS mode %s",response);
    bool enabled=at("AT+CGNSPWR=1");
    int power=-1;
    if(at("AT+CGNSPWR?")) {
        const char *state=strstr(response,"+CGNSPWR:");
        if(state && sscanf(state,"+CGNSPWR: %d",&power)!=1)power=-1;
    }
    gnss_enabled=power<0?enabled:power==1;
    next_gnss_log=0;
    ESP_LOGI("gnss","antenna_gpio48_ack=%d enable_ack=%d power=%d",antenna,enabled,power);
}

void modem_gnss_search_finished(bool found)
{
    if(found) {missed_searches=0;return;}
    if(++missed_searches<3)return;
    missed_searches=0;
    ESP_LOGW("gnss","Restarting GNSS after three failed searches");
    if(!at("AT+CGNSPWR=0"))ESP_LOGW("gnss","GNSS shutdown unconfirmed");
    vTaskDelay(pdMS_TO_TICKS(1000));
    sim7000_gnss_start();
}

static int satellite_count(char **fields,size_t count,size_t i)
{
    if(i>=count || !*fields[i] || strlen(fields[i])>3 || fields[i][strspn(fields[i],"0123456789")])return -1;
    return atoi(fields[i]);
}
#endif

esp_err_t modem_start(void)
{
    uart_config_t config = {.baud_rate = MODEM_BAUD, .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT};
    esp_err_t err = uart_is_driver_installed(UART_NUM_1) ? ESP_OK : uart_driver_install(UART_NUM_1, 4096, 0, 0, NULL, 0);
    if (err != ESP_OK) return err;
    if ((err = uart_param_config(UART_NUM_1, &config)) != ESP_OK) return err;
    if ((err = uart_set_pin(UART_NUM_1, MODEM_TX, MODEM_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE)) != ESP_OK) return err;
    gpio_set_direction(MODEM_DTR, GPIO_MODE_OUTPUT);
    // The modem can remain in PPP after an ESP32 reset; AT&D2 makes DTR terminate it.
    gpio_set_level(MODEM_DTR, 1);
    vTaskDelay(pdMS_TO_TICKS(1100));
    gpio_set_level(MODEM_DTR, 0);
    vTaskDelay(pdMS_TO_TICKS(300));
    // PWRKEY toggles power. A modem left hung by an ESP32 brownout is still on, so the first
    // pulse switches it off and only the second boots it again.
    bool responsive=probe_modem();
#ifdef TRACKER_CMUX
    if(!responsive) {
        ESP_LOGI("cellular","Checking for inherited CMUX session");
        cmux_escape();
        uart_write_bytes(UART_NUM_1,"\r",1);
        responsive=probe_modem();
        if(responsive)ESP_LOGI("cellular","Recovered raw UART after CMUX close");
    }
#endif
    for (unsigned pulse = 1; !responsive && pulse <= 2; pulse++) {
        ESP_LOGI("modem","No AT response; applying PWRKEY pulse %u",pulse);
        gpio_set_level(GPIO_NUM_4, 0);
        gpio_set_direction(GPIO_NUM_4, GPIO_MODE_OUTPUT);
        gpio_set_level(GPIO_NUM_4, 1);
        vTaskDelay(pdMS_TO_TICKS(1200));
        gpio_set_level(GPIO_NUM_4, 0);
        vTaskDelay(pdMS_TO_TICKS(6000));
        responsive=probe_modem();
    }
    if (!responsive) return ESP_ERR_TIMEOUT;
    if (!at("ATE0")) return ESP_FAIL;
#ifdef TRACKER_TCALL
    if(!at("AT+CGMM") || !strstr(response,"A7670E"))return ESP_FAIL;
#else
    at("AT+CLTS=1");
#endif
    tracker_config_t settings=runtime_config();
    if(settings.apn[0] && !configure_apn(&settings))
        ESP_LOGW("modem","Initial APN setup failed; SMS and GNSS remain available");
#ifdef TRACKER_TCALL
    if(!set_network_mode("AT+CNMP?","+CNMP:",2,"AT+CNMP=2"))return ESP_FAIL;
    ESP_LOGI("modem","Automatic LTE/GSM for SMS and data");
    gnss_enabled=start_a7670_gnss();
    if(!gnss_enabled)ESP_LOGW("gnss","GNSS startup failed");
#else
    if(!set_network_mode("AT+CMNB?","+CMNB:",3,"AT+CMNB=3")
            || !set_network_mode("AT+CNMP?","+CNMP:",13,"AT+CNMP=13"))return ESP_FAIL;
    ESP_LOGI("modem","Network policy: GSM for SMS; LTE-M/NB-IoT preferred for data with GSM fallback");
#ifndef TRACKER_LOG_TEST
    if(at("AT+IPR=115200"))uart_set_baudrate(UART_NUM_1,115200);
#endif
    missed_searches=0;
    sim7000_gnss_start();
#endif
    return ESP_OK;
}

bool modem_power_off(void)
{
    powered_down=false;
#ifdef TRACKER_TCALL
    if(gnss_enabled && (!have_fix || !at_timeout("AT+CGNSSPWR=0,1",10000)))at("AT+CGNSSPWR=0");
    gnss_enabled=have_fix=false;
    powered_down=at_timeout("AT+CPOF",15000);
    vTaskDelay(pdMS_TO_TICKS(5000));
#else
    at("AT+CGNSPWR=0");
    gnss_enabled=false;
    at("AT+CGPIO=0,48,1,0");
    at_timeout("AT+CPOWD=1",15000);
    int64_t deadline=esp_timer_get_time()+5000000;
    while(!powered_down && esp_timer_get_time()<deadline)receive(50);
#endif
    ready_sim=false;ready_sms=false;set_network(false);
    return powered_down;
}

bool modem_recover(unsigned stage)
{
    if(stage==1) {
        if(awaiting_terminal) {
            int64_t deadline=esp_timer_get_time()+3000000;
            while(!transaction_result && esp_timer_get_time()<deadline) receive(50);
            if(transaction_result) {
                awaiting_terminal=false;
                transaction_result=0;
            }
        }
        if(!probe_modem() || !at("ATE0") || !at_timeout("AT+CGATT=0",30000)
                || !at_timeout("AT+COPS=0",30000)) return false;
        if(!gnss_enabled) {
#ifdef TRACKER_TCALL
            if(!start_a7670_gnss())return false;
#else
            if(!at("AT+CGNSPWR=1")) return false;
#endif
            gnss_enabled=true;
        }
        return true;
    }
    if(stage==2) {
#ifdef TRACKER_TCALL
        if(!modem_restart_allowed())return false;
        if(probe_failed) {
            // No command channel for CPOF. modem_start checks DTR and AT before
            // each PWRKEY pulse so an already powered-down unit boots on pulse one.
            gnss_enabled=have_fix=gnss_ready=false;
            ready_sim=ready_sms=false;set_network(false);
        } else modem_power_off();
        bool ready=modem_start()==ESP_OK;
        restart_after=esp_timer_get_time()+60000000;
        return ready;
#else
        modem_power_off();
        return modem_start()==ESP_OK;
#endif
    }
    return false;
}

#ifndef TRACKER_TCALL
static bool decimal(const char *text, double *out)
{
    if (!*text) return false;
    char *end;
    *out = strtod(text, &end);
    return !*end && isfinite(*out);
}

#endif
bool modem_read_time(time_t *utc)
{
    if(!ready_sim || !at("AT+CCLK?"))return false;
    const char *entry=strstr(response,"+CCLK:");
    char clock[24];int used=0;
    if(!entry || sscanf(entry,"+CCLK: \"%20[^\"\r\n]\"%n",clock,&used)!=1 || !used || strlen(clock)!=20
            || (entry[used]!='\n' && entry[used]!=0))return false;
    for(unsigned i=0;i<20;i++) {
        char expected=i==2 || i==5?'/':i==8?',':i==11 || i==14?':':0;
        if(expected) {if(clock[i]!=expected)return false;}
        else if(i==17) {if(clock[i]!='+' && clock[i]!='-')return false;}
        else if(!isdigit((unsigned char)clock[i]))return false;
    }
    int year,month,day,hour,minute,second,zone;char sign;
    if(sscanf(clock,"%2d/%2d/%2d,%2d:%2d:%2d%c%2d",&year,&month,&day,&hour,&minute,&second,&sign,&zone)!=8
            || year<25 || month<1 || month>12 || day<1 || day>31 || hour>23 || minute>59 || second>59
            || zone>(sign=='-'?47:48))return false;
    struct tm value={.tm_year=year+100,.tm_mon=month-1,.tm_mday=day,.tm_hour=hour,.tm_min=minute,.tm_sec=second};
    time_t result=mktime(&value);
    if(result<0 || value.tm_year!=year+100 || value.tm_mon!=month-1 || value.tm_mday!=day)return false;
    result+=(sign=='-'?1:-1)*zone*15*60;
    if(result<1735689600)return false;
    *utc=result;return true;
}

bool modem_read_fix(tracker_fix_t *fix)
{
#ifdef TRACKER_TCALL
    static int64_t retry_at;
    if(!gnss_enabled) {
        gnss_state="starting";
        if(esp_timer_get_time()<retry_at)return false;
        retry_at=esp_timer_get_time()+60000000;
        gnss_enabled=start_a7670_gnss();
        if(!gnss_enabled)return false;
    }
    if(!at("AT+CGNSSINFO")) {gnss_state="at_failed";gnss_enabled=false;return false;}
    if(!a7670_fix(response,fix)) {
        const char *mode=response+strlen("+CGNSSINFO:");
        bool no_3d=!strncmp(response,"+CGNSSINFO:",11) && mode[strspn(mode," ")]!='3';
        gnss_state=no_3d?"no_3d":"invalid";
        if(no_3d)assist_a7670();
        else no_3d_since=0;
        return false;
    }
    no_3d_since=0;
    gnss_state="parsed";
    have_fix=true;
    return true;
#else
    int64_t now=esp_timer_get_time();
    bool report=now>=next_gnss_log;
    if(report)next_gnss_log=now+15000000;
    if (!at("AT+CGNSINF")) {
        gnss_state="at_failed";
        if(report)ESP_LOGW("gnss","CGNSINF query failed");
        return false;
    }
    gnss_state="invalid";
    char *line = strstr(response, "+CGNSINF:");
    if (!line) return false;
    char *fields[22];
    size_t count = gnss_split_fields(line, fields, 22);
    if(report)ESP_LOGI("gnss","run=%d fix=%d view=%d used=%d",
        satellite_count(fields,count,0),satellite_count(fields,count,1),
        satellite_count(fields,count,14),satellite_count(fields,count,15));
    if(count<2)return false;
    if(!strcmp(fields[0],"0")) {gnss_state="off";return false;}
    if(strcmp(fields[0],"1"))return false;
    if(!strcmp(fields[1],"0")) {gnss_state="no_fix";return false;}
    if(count<7 || strcmp(fields[1],"1"))return false;
    size_t length = strlen(fields[2]);
    if (length != 18 || fields[2][14] != '.') return false;
    for (size_t i = 0; i < length; ++i) if (i != 14 && !isdigit((unsigned char)fields[2][i])) return false;
    tracker_fix_t next = {.hdop=-1, .course=-1};
    if (!decimal(fields[3], &next.latitude) || !decimal(fields[4], &next.longitude) ||
        !decimal(fields[6], &next.speed_kmh) || fabs(next.latitude) > 90 || fabs(next.longitude) > 180 || next.speed_kmh < 0) return false;
    if(count>10 && fields[10][0] && (!decimal(fields[10],&next.hdop) || next.hdop<0 || next.hdop>99.9))return false;
    if(count>7 && fields[7][0] && (!decimal(fields[7],&next.course) || next.course<0 || next.course>=360))next.course=-1;
    strcpy(next.utc, fields[2]);
    gnss_state="parsed";
    *fix = next;
    return true;
#endif
}

#ifndef TRACKER_TCALL
static bool restore_sms_network(void)
{
    set_network(false);
    int64_t started=esp_timer_get_time();
    bool restored=set_network_mode("AT+CNMP?","+CNMP:",13,"AT+CNMP=13");
    ESP_LOGI("timing","stage=gsm_select ms=%llu ok=%u",(unsigned long long)((esp_timer_get_time()-started)/1000),restored);
    if(!restored) {
        ESP_LOGW("modem","Could not restore GSM for SMS");return false;
    }
    gsm_return_since=started;
    ESP_LOGI("modem","GSM selected for SMS; waiting for network registration");
    return true;
}

#endif
static bool wait_data_registration(bool lte,bool roaming,unsigned timeout_ms)
{
    int64_t started=esp_timer_get_time();
    uint64_t deadline=started+(uint64_t)timeout_ms*1000;
    int status=-1;bool allowed=false;
    do {
        status=packet_registration(false);
#ifdef TRACKER_TCALL
        if(awaiting_terminal)break;
        lte=serving_lte;
#endif
        if((lte?serving_lte:serving_gsm) && registered_status(status)) {
            set_network(true);allowed=status==1 || roaming;break;
        }
        vTaskDelay(pdMS_TO_TICKS(1000));
    } while((uint64_t)esp_timer_get_time()<deadline);
    if(!allowed)set_network(false);
    ESP_LOGI("timing","stage=%s_registration ms=%llu status=%d allowed=%u",lte?"lte":"gsm",
        (unsigned long long)((esp_timer_get_time()-started)/1000),status,allowed);
    return allowed;
}

#ifdef TRACKER_TCALL
bool modem_session_allowed(bool roaming)
{
    if(!ready_sim)return false;
    int status=packet_registration(false);
    return status==1 || (status==5 && roaming);
}
#endif

bool modem_data_begin(const tracker_config_t *config,bool prefer_lte)
{
    int64_t started=esp_timer_get_time();
    bool configured=ready_sim && configure_apn(config);
    ESP_LOGI("timing","stage=apn ms=%llu ok=%u",(unsigned long long)((esp_timer_get_time()-started)/1000),configured);
    if(!configured)return false;
#ifdef TRACKER_TCALL
    bool allowed=wait_data_registration(prefer_lte,config->roaming,45000);
    bool using_lte=serving_lte;
#else
    bool allowed=false;
    if(prefer_lte) {
        set_network(false);
        ESP_LOGI("cellular","Selecting LTE for data; SMS polling pauses during exchange");
        started=esp_timer_get_time();
        bool selected=set_network_mode("AT+CNMP?","+CNMP:",38,"AT+CNMP=38");
        ESP_LOGI("timing","stage=lte_select ms=%llu ok=%u",(unsigned long long)((esp_timer_get_time()-started)/1000),selected);
        allowed=selected && wait_data_registration(true,config->roaming,45000);
    }
    bool using_lte=allowed;
    if(!allowed) {
        if(prefer_lte)ESP_LOGI("cellular","LTE unavailable or roaming disallowed; trying GSM data");
        allowed=restore_sms_network() && wait_data_registration(false,config->roaming,30000);
    }
#endif
    started=esp_timer_get_time();
    bool attached=allowed && at("AT&D2") && at_timeout("AT+CGATT=1",30000);
    ESP_LOGI("timing","stage=packet_attach ms=%llu ok=%u",(unsigned long long)((esp_timer_get_time()-started)/1000),attached);
    if(!attached) {
#ifndef TRACKER_TCALL
        restore_sms_network();
#endif
        return false;
    }
#ifdef TRACKER_CMUX
#ifndef CONFIG_TRACKER_SERIAL_LIVE
    if(prefer_lte && !mux_disabled && power_live_tracking(POWER_SOURCE_EXTERNAL) && cmux_prepare()) {
        mux_disabled=true;
        if(at_timeout("AT+CMUX=0,0,5,127",9000) || (transaction_result<0 && at_timeout("AT+CMUX=0",9000))) {
            vTaskDelay(pdMS_TO_TICKS(150));
            bool ok=cmux_open() && at("ATE0") && at("AT+CPIN?") && strstr(response,"+CPIN: READY");
            if(ok) {
                command_channel=MUX_DATA;
                ok=at("ATE0");
            }
            if(!ok) {
                command_channel=MUX_AT;
                cmux_close();
                ESP_LOGW("cellular","CMUX handshake failed, restoring serial mode");
                if(!probe_modem())return false;
            }
        } else {
            ESP_LOGW("cellular","CMUX unavailable, using serial mode");
            if(awaiting_terminal)return false;
        }
    }
#endif
#endif
    ESP_LOGI("cellular","Dialing mobile data over %s",using_lte?"LTE":"GSM");
    started=esp_timer_get_time();
    bool connected=at_timeout("ATD*99***1#",30000);
    ESP_LOGI("timing","stage=modem_dial ms=%llu ok=%u",(unsigned long long)((esp_timer_get_time()-started)/1000),connected);
#ifdef TRACKER_CMUX
    command_channel=MUX_AT;
    if(cmux_active() && connected)mux_disabled=false;
#endif
    if(connected)return true;
    modem_data_end();return false;
}

void modem_data_end(void)
{
#ifdef TRACKER_CMUX
    if(cmux_active()) {
        cmux_close();
        if(probe_modem())return;
        mux_disabled=true;
        ESP_LOGW("cellular","CMUX close did not restore AT");
    }
#endif
    int64_t started=esp_timer_get_time();
    gpio_set_level(MODEM_DTR,1);vTaskDelay(pdMS_TO_TICKS(1100));gpio_set_level(MODEM_DTR,0);
    vTaskDelay(pdMS_TO_TICKS(300));
    line_used=0;line_overflow=false;transaction_result=0;awaiting_terminal=false;
    bool ready=at("AT");
    if(!ready) {
        vTaskDelay(pdMS_TO_TICKS(1100));command_write("+++",3);vTaskDelay(pdMS_TO_TICKS(1100));
        line_used=0;line_overflow=false;transaction_result=0;awaiting_terminal=false;
        at("ATH");
        ready=at("AT");
    }
    ESP_LOGI("timing","stage=modem_hangup ms=%llu",(unsigned long long)((esp_timer_get_time()-started)/1000));
    if(!ready) {
        hangup_failures++;
        ready_sim=false;ready_sms=false;set_network(false);
        ESP_LOGW("cellular","No AT response after PPP exit");
        return;
    }
    ESP_LOGI("cellular","Returned to modem commands");
#ifndef TRACKER_TCALL
    restore_sms_network();
#endif
}

void modem_save_sleep(modem_sleep_state_t *state,unsigned sleep_seconds)
{
    uint64_t wake=esp_timer_get_time()/1000000+sleep_seconds;
    state->budget_until=budget_until>wake?budget_until-wake:0;
    state->sent=sent;state->delete_pending=delete_pending;
}
void modem_resume_sleep(const modem_sleep_state_t *state)
{budget_until=state->budget_until;sent=state->sent;delete_pending=state->delete_pending;}
