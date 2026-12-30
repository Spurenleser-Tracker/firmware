#include "usb_console.h"
#include "board.h"
#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "nvs_flash.h"
#include "bootloader_random.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "storage.h"
#include "modem.h"
#include "cellular.h"
#include "runtime.h"
#include "ble_transport.h"
#include "uploader.h"
#include "upload_queue.h"
#include "retry_policy.h"
#include "battery.h"
#include "status_led.h"
#include "firmware_identity.h"
#include "ota.h"
#include "power_policy.h"
#include "energy_policy.h"
#include "motion_policy.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "esp_attr.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>
#include <inttypes.h>
#include <sys/time.h>
#include "psa/crypto.h"

bool modem_store_sms(const char *pdu)
{
    size_t length=strlen(pdu);if(!length || length>512 || (length&1))return false;
    char normalized[513];for(size_t i=0;i<=length;i++)normalized[i]=(pdu[i]>='a' && pdu[i]<='f')?pdu[i]-32:pdu[i];
    uint8_t hash[32];size_t written=0;if(psa_crypto_init()!=PSA_SUCCESS || psa_hash_compute(PSA_ALG_SHA_256,(const uint8_t *)normalized,length,hash,sizeof(hash),&written)!=PSA_SUCCESS)return false;
    char id[65];for(unsigned i=0;i<32;i++)snprintf(id+2*i,3,"%02x",hash[i]);
    unsigned total=(length+119)/120;
    for(unsigned part=0;part<total;part++) {
        char data[256];snprintf(data,sizeof(data),"{\"message_id\":\"%s\",\"part\":%u,\"total\":%u,\"pdu\":\"%.*s\"}",id,part,total,120,normalized+120*part);
        if(!journal_append("modem","sms_part",NULL,data))return false;
    }
    return true;
}

static void storage_status(void)
{
    const char *backend=journal_backend();
    runtime_storage(!strcmp(backend,"sd"),!strcmp(backend,"flash"));
}
static void sms_command(const char *phone,const char *command,char *reply,unsigned capacity)
{
    bool sim,sms,registered;
    modem_state(&sim,&sms,&registered);
    runtime_modem_state(sim,sms,registered);
    runtime_sms(phone,command,reply,capacity);
}
static void poll_sms(void)
{
    modem_sms_poll(sms_command);
    if(time(NULL)<1735689600) {
        time_t network_time;
        if(modem_read_time(&network_time)) {
            struct timeval wall={.tv_sec=network_time};
            if(settimeofday(&wall,NULL)==0)ESP_LOGI("clock","Initial UTC time obtained from modem clock");
        }
    }
    bool sim,sms,registered;
    modem_state(&sim,&sms,&registered);
    runtime_modem_state(sim,sms,registered);
}
static atomic_bool preparing_sleep,ble_stopped;
static RTC_DATA_ATTR runtime_sleep_state_t retained_access;
static RTC_DATA_ATTR modem_sleep_state_t retained_sms;
static int battery_mv,battery_level;
static unsigned cycle_seconds,send_seconds;
static unsigned live_points;
static uint64_t live_started;
static bool tracking_moving;
static retry_policy_t upload_retry;
static RTC_DATA_ATTR retry_policy_t retained_retry;
static RTC_DATA_ATTR uint32_t retained_retry_magic;
static RTC_DATA_ATTR stay_anchor_t retained_stay;
static RTC_DATA_ATTR battery_motion_t battery_motion;
static RTC_DATA_ATTR uint32_t upload_elapsed_s;
static power_source_t saved_power,candidate_power;
static uint64_t candidate_power_since;
static uint64_t last_gnss_us;
static unsigned gnss_search_ms,gnss_failures,recovery_count;
static motion_state_t tracking_state;
static char last_fix_utc[24];
static bool journal_ready;
static power_source_t power_source;
static const char *power_source_name(void)
{
    return power_source==POWER_SOURCE_EXTERNAL?"external":power_source==POWER_SOURCE_BATTERY?"battery":"unknown";
}
static const char *source_name(power_source_t source)
{
    return source==POWER_SOURCE_EXTERNAL?"external":source==POWER_SOURCE_BATTERY?"battery":"unknown";
}
static bool diagnostic_event(const char *type,const char *data)
{
    if(!journal_ready)return false;
    char timestamp[32];time_t now=time(NULL);struct tm wall;const char *utc=NULL;
    if(now>=1735689600 && gmtime_r(&now,&wall)){strftime(timestamp,sizeof(timestamp),"%Y-%m-%dT%H:%M:%SZ",&wall);utc=timestamp;}
    bool ok=journal_append("device",type,utc,data);
    if(!ok)ESP_LOGW("diagnostics","Cannot persist event type=%s",type);
    return ok;
}
static void observe_power(void)
{
    if(!journal_ready || power_source==POWER_SOURCE_UNKNOWN)return;
    uint64_t now=esp_timer_get_time();
    if(candidate_power!=power_source) {candidate_power=power_source;candidate_power_since=now;}
    if(saved_power==power_source || now-candidate_power_since<3000000)return;
    if(saved_power!=POWER_SOURCE_UNKNOWN) {
        char data[160];snprintf(data,sizeof(data),"{\"from\":\"%s\",\"to\":\"%s\",\"battery_mv\":%d,\"battery_percent\":%d}",
            source_name(saved_power),source_name(power_source),battery_mv,battery_level);
        if(!diagnostic_event("power_change",data))return;
    }
    saved_power=power_source;
    nvs_handle_t cache;
    if(nvs_open("diagnostics",NVS_READWRITE,&cache)==ESP_OK) {
        nvs_set_u8(cache,"power",(uint8_t)saved_power);nvs_commit(cache);nvs_close(cache);
    }
}
static void sample_battery(void)
{
    power_source_t previous_source=power_source;
    unsigned previous_cycle=cycle_seconds;
    power_reading_t first=battery_read();
    vTaskDelay(pdMS_TO_TICKS(100));
    power_reading_t reading=battery_read();
    power_source=first.source==reading.source?reading.source:POWER_SOURCE_UNKNOWN;
    battery_mv=reading.millivolts;battery_level=reading.percent;
    status_led_power(power_source==POWER_SOURCE_EXTERNAL,power_source==POWER_SOURCE_BATTERY,battery_level);
    if(power_source==POWER_SOURCE_EXTERNAL)battery_motion=(battery_motion_t){0};
    tracking_moving=power_source==POWER_SOURCE_BATTERY?battery_motion.moving_cycles>0:tracking_state==MOTION_MOVING;
    tracker_config_t config=runtime_config();
    power_timing_t timing=energy_timing(config.timing,power_source,battery_level,tracking_moving);
    power_set_timing(&timing);
    if(!power_live_tracking(power_source)) {
        live_started=0;live_points=0;
    } else if(!live_started) {
        live_started=esp_timer_get_time();
        if(!upload_retry.failures)upload_retry.next_us=0;
    }
    cycle_seconds=power_record_interval(power_source,battery_level,tracking_moving);
    send_seconds=power_send_interval(power_source,battery_level,tracking_moving);
    runtime_battery(battery_mv,battery_level,cycle_seconds,send_seconds,power_source==POWER_SOURCE_EXTERNAL);
    if(previous_cycle!=cycle_seconds || previous_source!=power_source)ESP_LOGI("power","Source=%s; ADC=%d mV; estimate=%d%% valid=%u; cycle=%u seconds",
        power_source_name(),battery_mv,battery_level,reading.measurement_valid,cycle_seconds);
    observe_power();
}
static void sleep_until_next_cycle(uint64_t started)
{
    sample_battery();
    if(!power_should_sleep(power_source))return;
    atomic_store(&preparing_sleep,true);
    while(!atomic_load(&ble_stopped))vTaskDelay(pdMS_TO_TICKS(20));
    runtime_quiesce();
    bool off=modem_power_off();
    ESP_LOGI("power","Modem power off confirmed=%u",off);
    uart_driver_delete(UART_NUM_1);
    gpio_set_direction(MODEM_TX,GPIO_MODE_INPUT);
    gpio_set_level(GPIO_NUM_4,0);gpio_set_direction(GPIO_NUM_4,GPIO_MODE_OUTPUT);
    gpio_set_level(MODEM_DTR,0);gpio_set_direction(MODEM_DTR,GPIO_MODE_OUTPUT);
    gpio_hold_en(GPIO_NUM_4);gpio_hold_en(MODEM_DTR);gpio_deep_sleep_hold_en();
    sample_battery();
    if(!power_should_sleep(power_source)) {
        ESP_LOGI("power","External power connected during shutdown; restarting awake");
        esp_restart();
    }
    uint64_t elapsed=esp_timer_get_time()-started;
    uint64_t delay=cycle_sleep_us(cycle_seconds,elapsed);
    upload_elapsed_s=battery_upload_elapsed(upload_elapsed_s,elapsed+delay);
    retained_retry=upload_retry;
    retained_retry.next_us=retry_after_sleep(&upload_retry,esp_timer_get_time(),delay);
    retained_retry_magic=0x53505239;
    char sleep_data[120];snprintf(sleep_data,sizeof(sleep_data),"{\"stage\":\"sleep\",\"seconds\":%u,\"modem_off\":%s}",(unsigned)(delay/1000000),off?"true":"false");
    diagnostic_event("diagnostics",sleep_data);
    journal_ready=false;journal_close();
    runtime_save_sleep(&retained_access,(delay+999999)/1000000);
    modem_save_sleep(&retained_sms,(delay+999999)/1000000);
    ESP_ERROR_CHECK(esp_sleep_enable_timer_wakeup(delay));
    ESP_LOGI("power","Deep sleep for %llu seconds; timer wake; interval=%u",(unsigned long long)(delay/1000000),cycle_seconds);
    energy_sleep(delay);
    status_led_sleep();
    esp_deep_sleep_start();
}
static const char *tracking_name(void)
{
    if(power_source==POWER_SOURCE_BATTERY && tracking_moving)return "moving";
    if(!power_motion_enabled(power_source,battery_level))return "energy_save";
    if(tracking_state==MOTION_MOVING)return "moving";
    return tracking_state==MOTION_STATIONARY?"stationary":"unknown";
}
static const char *fix_state="idle";
static bool read_fresh_fix(tracker_fix_t *fix)
{
    if(!modem_read_fix(fix)) {
        modem_diagnostics_t info;modem_diagnostics(&info);
        fix_state=info.gnss_state;
        return false;
    }
    if(fix->hdop>5) {fix_state="hdop";return false;}
    if(!strcmp(last_fix_utc,fix->utc)) {fix_state="duplicate";return false;}
    fix_state="fresh";
    snprintf(last_fix_utc,sizeof(last_fix_utc),"%s",fix->utc);
    last_gnss_us=esp_timer_get_time();
#ifdef CONFIG_TRACKER_USB_POSITION_LOG
    ESP_LOGI("gnss","Fix UTC=%s latitude=%.6f longitude=%.6f HDOP=%.1f",
        fix->utc,fix->latitude,fix->longitude,fix->hdop);
#endif
    status_led_fix();
    return true;
}
// The first fix after a GNSS start is often tens of metres off while the receiver converges.
// Skip the first seconds, then record the median of the next fixes.
#define FIX_SETTLE_SKIP_US 10000000
#define FIX_SETTLE_LIMIT_US 25000000
#define FIX_SETTLE_SAMPLES 5
#define FIX_SETTLE_MOVING_KMH 5.0
static void settle_fix(tracker_fix_t *fix)
{
    double latitudes[FIX_SETTLE_SAMPLES],longitudes[FIX_SETTLE_SAMPLES];unsigned count=0;
    uint64_t started=esp_timer_get_time();
    while(count<FIX_SETTLE_SAMPLES && (uint64_t)esp_timer_get_time()-started<FIX_SETTLE_LIMIT_US) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        tracker_fix_t next={0};
        if(!read_fresh_fix(&next))continue;
        *fix=next;
#ifdef TRACKER_TCALL
        // At startup a stationary A7670E can briefly report road speed.
        if(next.speed_kmh>FIX_SETTLE_MOVING_KMH || next.hdop>2) {
            count=0;
            continue;
        }
#else
        if(next.speed_kmh>FIX_SETTLE_MOVING_KMH)return;
#endif
        if((uint64_t)esp_timer_get_time()-started<FIX_SETTLE_SKIP_US || next.hdop>2)continue;
        latitudes[count]=next.latitude;longitudes[count]=next.longitude;count++;
#ifdef TRACKER_TCALL
        if(count==FIX_SETTLE_SAMPLES && !fix_cluster(latitudes,longitudes,count,10.0)) {
            --count;
            memmove(latitudes,latitudes+1,count*sizeof(double));
            memmove(longitudes,longitudes+1,count*sizeof(double));
        }
#endif
    }
#ifdef TRACKER_TCALL
    if(count<FIX_SETTLE_SAMPLES) {
        ESP_LOGW("gnss","No stable window, using latest valid 3D fix");
        return;
    }
#endif
    if(fix_median(latitudes,longitudes,count,&fix->latitude,&fix->longitude))
        ESP_LOGI("gnss","Settled fix from %u samples in %llu ms",count,(unsigned long long)((esp_timer_get_time()-started)/1000));
}
static void record_position(const tracker_fix_t *fix,bool wake_fix,bool buffered)
{
#ifdef TRACKER_TCALL
    tracker_fix_t filtered=*fix;
    if(tracking_state!=MOTION_MOVING) {
        filtered.speed_kmh=0;
        filtered.course=-1;
    } else {
        retained_stay.count=0;
    }
    fix=&filtered;
#endif
    struct tm utc={0};
    if(!buffered && sscanf(fix->utc,"%4d%2d%2d%2d%2d%2d",&utc.tm_year,&utc.tm_mon,&utc.tm_mday,&utc.tm_hour,&utc.tm_min,&utc.tm_sec)==6 && utc.tm_year>=2025) {
        utc.tm_year-=1900;utc.tm_mon--;struct timeval wall={.tv_sec=mktime(&utc)};settimeofday(&wall,NULL);
    }
    double latitude=fix->latitude,longitude=fix->longitude;
    stay_observe(&retained_stay,wake_fix,fix->speed_kmh,&latitude,&longitude);
    bool live=power_live_tracking(power_source);
    char data[384];
    snprintf(data,sizeof(data),"{\"latitude\":%.6f,\"longitude\":%.6f,\"speed_kmh\":%.3f,\"valid\":true,\"battery_mv\":%d,\"battery_percent\":%d,\"cycle_seconds\":%u,\"power_source\":\"%s\",\"tracking_mode\":\"%s\",\"send_seconds\":%u,\"hdop\":%.1f,\"course\":%.0f,\"stay_fixes\":%u%s}",
        latitude,longitude,fix->speed_kmh,battery_mv,battery_level,cycle_seconds,power_source_name(),tracking_name(),send_seconds,fix->hdop,fix->course,(unsigned)retained_stay.count,live?",\"live\":true":"");
    if(!journal_append("gnss","position",fix->utc,data))ESP_LOGE("tracker","Position journal write failed");
    else if(live)live_points++;
    if(buffered)return;
    tracker_fix_t reported=*fix;reported.latitude=latitude;reported.longitude=longitude;
    runtime_fix(&reported);
#if defined(TRACKER_TCALL) && defined(CONFIG_TRACKER_USB_POSITION_LOG)
    ESP_LOGI("gnss","Position UTC=%s latitude=%.6f longitude=%.6f",fix->utc,latitude,longitude);
#endif
}
static void record_battery(bool found)
{
    char data[256];
    snprintf(data,sizeof(data),"{\"battery_mv\":%d,\"battery_percent\":%d,\"cycle_seconds\":%u,\"fix\":%s,\"power_source\":\"%s\",\"tracking_mode\":\"%s\",\"send_seconds\":%u}",
        battery_mv,battery_level,cycle_seconds,found?"true":"false",power_source_name(),tracking_name(),send_seconds);
    char timestamp[32];time_t now=time(NULL);struct tm wall;
    const char *utc=NULL;
    if(now>=1735689600 && gmtime_r(&now,&wall)){strftime(timestamp,sizeof(timestamp),"%Y-%m-%dT%H:%M:%SZ",&wall);utc=timestamp;}
    if(!journal_append("device","battery",utc,data))ESP_LOGE("tracker","Battery journal write failed");
    storage_status();
}
static bool recover_link(unsigned stage,bool link_failure)
{
    char data[192];
    while(stage) {
#ifdef TRACKER_TCALL
        if(stage==2 && !modem_restart_allowed())return false;
#endif
        modem_diagnostics_t info;modem_diagnostics(&info);
#ifdef TRACKER_CMUX
        cellular_disconnect();
#endif
        recovery_count++;
        snprintf(data,sizeof(data),"{\"stage\":%u,\"phase\":\"start\",\"attempt\":%u,\"last_timeout\":\"%s\"}",
            stage,recovery_count,info.last_timeout);
        diagnostic_event("modem_recovery",data);
        bool responsive=modem_recover(stage);
        bool fast=responsive && power_source==POWER_SOURCE_EXTERNAL && link_failure &&
            retry_after_recovery(&upload_retry,esp_timer_get_time());
        snprintf(data,sizeof(data),"{\"stage\":%u,\"phase\":\"complete\",\"attempt\":%u,\"at_ready\":%s,\"fast_retry\":%s}",
            stage,recovery_count,responsive?"true":"false",fast?"true":"false");
        diagnostic_event("modem_recovery",data);
#ifdef TRACKER_TCALL
        if(stage==1 && !responsive && modem_silent()) {
            stage=2;
            continue;
        }
        if(responsive && stage==2 && !fast)poll_sms();
#endif
        return fast;
    }
    return false;
}
static bool send_attempt(void)
{
    if(runtime_settings_report_poll())upload_retry.next_us=0;
    uint64_t now=esp_timer_get_time();
    if(!retry_due(&upload_retry,now))return false;
    tracker_config_t config=runtime_config();
    modem_diagnostics_t modem;modem_diagnostics(&modem);
    upload_queue_stats_t queue={0};bool queue_ok=upload_queue_stats(config.server,10000,&queue);
    char data[360];
#ifdef TRACKER_TCALL
    static unsigned reported_agps;
    if(modem.agps_attempts!=reported_agps) {
        snprintf(data,sizeof(data),"{\"stage\":\"agps\",\"attempt\":%u,\"result\":\"%s\"}",modem.agps_attempts,modem.agps_result);
        if(diagnostic_event("diagnostics",data))reported_agps=modem.agps_attempts;
    }
#endif
    snprintf(data,sizeof(data),"{\"stage\":\"upload\",\"gnss_search_ms\":%u,\"gnss_failures\":%u,\"fix_age_s\":%d,\"at_timeouts\":%u,\"at_errors\":%u,\"modem_error\":%d,\"rssi\":%d,\"queue_records\":%u,\"queue_bytes\":%" PRIu64 ",\"queue_valid\":%s,\"queue_truncated\":%s}",
        gnss_search_ms,gnss_failures,last_gnss_us?(int)((now-last_gnss_us)/1000000):-1,modem.at_timeouts,modem.at_errors,modem.last_error_code,modem.signal_rssi,
        queue.pending_records,queue.pending_bytes,queue_ok?"true":"false",queue.truncated?"true":"false");
    diagnostic_event("diagnostics",data);
    upload_result_t result=uploader_run(&config);
    // The poll can change the next deadline, including the very next battery wake.
    sample_battery();
    if(result.kind!=UPLOAD_SKIPPED) {
        status_led_set(STATUS_LED_OFFLINE,result.kind!=UPLOAD_SUCCESS);
        status_led_set(STATUS_LED_UPLOAD_ERROR,result.kind==UPLOAD_STORAGE_FAILED);
    }
    bool live=power_live_tracking(power_source);
    if(live) {live_points=0;live_started=esp_timer_get_time();}
    unsigned wait=send_seconds;
    bool sim,sms,registered;modem_state(&sim,&sms,&registered);
    bool link_failure=result.kind==UPLOAD_CONNECT_FAILED || (result.kind==UPLOAD_TRANSPORT_FAILED && !registered);
    if(result.kind==UPLOAD_SUCCESS) {retry_succeeded(&upload_retry,now,live?0:send_seconds);upload_elapsed_s=0;}
    else if(result.kind!=UPLOAD_SKIPPED)wait=retry_failed(&upload_retry,esp_timer_get_time(),send_seconds,link_failure);
    else upload_retry.next_us=esp_timer_get_time()+(uint64_t)send_seconds*1000000;
    modem_diagnostics_t after;modem_diagnostics(&after);
    unsigned stage=link_failure?retry_recovery_stage(&upload_retry):0;
#ifdef TRACKER_TCALL
    if(modem_silent() || after.hangup_failures!=modem.hangup_failures)stage=2;
#endif
    bool fast=recover_link(stage,link_failure);
    if(fast)wait=5;
    unsigned session_uses=0;
#ifdef TRACKER_CMUX
    session_uses=cellular_session_uses();
#endif
    snprintf(data,sizeof(data),"{\"result\":%u,\"http_status\":%d,\"acknowledged\":%u,\"failures\":%u,\"next_retry_seconds\":%u,"
        "\"gnss_state\":\"%s\",\"last_timeout\":\"%s\",\"hangup_failures\":%u,\"ppp_session_uses\":%u}",
        (unsigned)result.kind,result.http_status,result.acknowledged,upload_retry.failures,wait,
        fix_state,after.last_timeout,after.hangup_failures,session_uses);
    diagnostic_event("upload_status",data);
    return fast;
}
static void expedited_upload(void)
{
    // A restart clears ready_sim. Refresh registration before the one expedited attempt.
    while(!retry_due(&upload_retry,esp_timer_get_time()))vTaskDelay(pdMS_TO_TICKS(100));
    poll_sms();
    send_attempt();
}
static void send_pending(void)
{
    if(send_attempt())expedited_upload();
}
static void sync_settings(void)
{
    static uint64_t next_poll;
    uint64_t now=esp_timer_get_time();
    if(now<next_poll)return;
    next_poll=now+1000000;
#ifdef TRACKER_CMUX
    tracker_config_t active=runtime_config();
    cellular_check_live(&active);
#endif
#ifdef TRACKER_TCALL
    // GNSS and SMS use the same UART. A silent modem must not wait for an upload deadline.
    if(modem_silent() && recover_link(2,upload_retry.link_failures!=0))expedited_upload();
#endif
    if(runtime_settings_report_poll()) {
        upload_retry.next_us=0;
        send_pending();
    }
}
static bool follow_motion(const tracker_fix_t *first,uint64_t *cycle_started)
{
    motion_tracker_t motion;motion_reset(&motion);
    uint64_t now=esp_timer_get_time(),probe_started=now,last_good=now,last_sample=now;
    uint64_t next_sample=now+30000000,next_upload=now+(uint64_t)send_seconds*1000000,next_sms=now+15000000;
    bool was_live=power_live_tracking(power_source);
    unsigned scheduled_send=send_seconds;
    if(was_live)live_started=now;
    motion_observe(&motion,now,true,first->latitude,first->longitude,first->speed_kmh);
#ifdef TRACKER_TCALL
    // Keep the first samples and then one every 10 s during a prolonged departure probe.
    static tracker_fix_t pending[26];
    uint64_t pending_time=0;
#else
    tracker_fix_t pending[4];
#endif
    unsigned pending_count=0;
    bool found=true,was_moving=false,continuous=power_source==POWER_SOURCE_EXTERNAL;
    // Outside Live Tracking, a moving tracker samples every 2 s and records every EXT_MOVING_RECORD
    // seconds plus a point at each turn, so the track follows the road instead of cutting corners.
    // T-Call also probes every 2 s when parked without increasing the journal rate.
    uint64_t last_record=now;double recorded_course=first->course;
    uint64_t unknown_since=0;
    for(;;) {
        sync_settings();
        sample_battery();
        now=esp_timer_get_time();
        if(power_source==POWER_SOURCE_UNKNOWN) {
            if(!unknown_since)unknown_since=now;
            if(now-unknown_since<3000000) {vTaskDelay(pdMS_TO_TICKS(200));continue;}
        } else unknown_since=0;
        if(!power_motion_enabled(power_source,battery_level))break;
        if(power_source!=POWER_SOURCE_EXTERNAL && tracking_state==MOTION_STATIONARY)break;
        continuous=continuous || power_source==POWER_SOURCE_EXTERNAL;
        bool live=power_live_tracking(power_source);
        if(send_seconds!=scheduled_send) {
            uint64_t deadline=now+(uint64_t)send_seconds*1000000;
            if(next_upload>deadline)next_upload=deadline;
            if(!upload_retry.failures && upload_retry.next_us>deadline)upload_retry.next_us=deadline;
            scheduled_send=send_seconds;
        }
        if(live!=was_live) {
            next_sample=now;
            next_upload=now+(uint64_t)send_seconds*1000000;
            was_live=live;
        }
        bool dense=power_source==POWER_SOURCE_EXTERNAL && tracking_moving;
#ifdef TRACKER_TCALL
        if(motion.moving_segments)dense=true;
#endif
        const power_timing_t *timing=power_timing();
        uint64_t every=(uint64_t)(dense?timing->ext_moving_record:timing->ext_record)*1000000;
        bool fast_probe=dense;
#ifdef TRACKER_TCALL
        fast_probe=fast_probe || power_source==POWER_SOURCE_EXTERNAL;
#endif
        uint64_t period=live?1000000:fast_probe?2000000:every<30000000?every:30000000;
        if(energy_enabled() && !live && !dense) {
            period=(uint64_t)energy_probe_seconds()*1000000;
            fast_probe=true;
        }
        if((live || fast_probe) && next_sample>last_sample+period)next_sample=last_sample+period;
        if(now>=next_sample) {
            tracker_fix_t fix={0};found=read_fresh_fix(&fix);
            last_sample=esp_timer_get_time();
            // Skip missed deadlines after a blocking modem operation, never invent catch-up points.
            if(live)next_sample=(now-next_sample>=period?now:next_sample)+period;
            else next_sample+=((last_sample-next_sample)/period+1)*period;
            motion_state_t previous=tracking_state;
            motion.rapid_probe=energy_enabled();
            tracking_state=motion_observe(&motion,last_sample,found,fix.latitude,fix.longitude,fix.speed_kmh);
            tracking_moving=tracking_state==MOTION_MOVING;
            bool departing=energy_enabled() && previous!=MOTION_MOVING && tracking_moving;
            if(found)energy_position(true,tracking_state==MOTION_STATIONARY,fix.latitude,fix.longitude,fix.speed_kmh);
            sample_battery();
            if(departing && !upload_retry.failures) {
                next_upload=last_sample;
                upload_retry.next_us=0;
            }
            bool publish=found;
            if(found)last_good=last_sample;
#ifdef TRACKER_TCALL
            if(found && !tracking_moving) {
                if(motion.moving_segments) {
                    if(motion.moving_segments==1)pending_count=0;
                    if(pending_count<sizeof(pending)/sizeof(pending[0]) &&
                       (pending_count<8 || last_sample-pending_time>=10000000)) {
                        pending[pending_count++]=fix;
                        pending_time=last_sample;
                    }
                    publish=false;
                } else {
                    pending_count=0;
                    fix.latitude=motion.anchor_latitude;
                    fix.longitude=motion.anchor_longitude;
                }
            }
#endif
            if(publish) {
                if(tracking_moving || power_source==POWER_SOURCE_EXTERNAL) {
                    bool pending_flushed=pending_count>0;
                    for(unsigned i=0;i<pending_count;i++)record_position(&pending[i],false,true);
                    pending_count=0;
                    uint64_t since=last_sample-last_record;
                    // One second of slack keeps a 30 s record interval from drifting to 60 s.
                    bool due=live || departing || since+1000000>=every || pending_flushed
                        || (dense && since>=3000000 && turn_detected(recorded_course,fix.course,fix.speed_kmh));
                    if(due) {
                        record_position(&fix,false,false);
                        last_record=last_sample;recorded_course=fix.course;
                    }
                    was_moving=was_moving || tracking_moving;
                } else if(tracking_state==MOTION_STATIONARY) {
                    if(was_moving)record_position(&fix,false,false);
                } else if(pending_count<sizeof(pending)/sizeof(pending[0]))pending[pending_count++]=fix;
            }
            if(previous!=tracking_state)ESP_LOGI("motion","State=%s; record=%u send=%u seconds",tracking_name(),cycle_seconds,send_seconds);
            if(tracking_state==MOTION_STATIONARY && power_source!=POWER_SOURCE_EXTERNAL)break;
        }
        now=esp_timer_get_time();
        if(power_source==POWER_SOURCE_EXTERNAL && now-last_good>=120000000) {
            tracking_state=MOTION_UNKNOWN;
            motion_reset(&motion);
            energy_position(false,false,0,0,0);
        }
        if(power_source!=POWER_SOURCE_EXTERNAL && (now-last_good>=120000000 || (!was_moving && now-probe_started>=120000000))) {
            tracking_state=MOTION_UNKNOWN;
            ESP_LOGI("motion","Observation inconclusive; returning to periodic checks");
            break;
        }
        live=power_live_tracking(power_source);
        bool due=live?live_upload_due(live_points,now-live_started):now>=next_upload;
        if((tracking_moving || power_source==POWER_SOURCE_EXTERNAL) && due && (!live || retry_due(&upload_retry,now))) {
            record_battery(found);
            send_pending();
            scheduled_send=send_seconds;
            next_upload=now+(uint64_t)scheduled_send*1000000;
            continue;
        }
        if(now>=next_sms) {poll_sms();next_sms=esp_timer_get_time()+15000000;}
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if(was_moving || continuous)*cycle_started=last_sample;
    sample_battery();
    return found;
}
static void modem_task(void *arg)
{
    (void)arg;
    uint64_t started=0;
    bool ready=false;
    tracker_config_t config=runtime_config();
    bool commissioning=!config.phones[0][0];
    bool sleep_wake=esp_reset_reason()==ESP_RST_DEEPSLEEP;
    int64_t grace=sleep_wake?0:STATUS_LED_STARTUP_MS*1000;
    for(;;) {
        tracking_moving=false;tracking_state=MOTION_UNKNOWN;
        sample_battery();
        if(!ready) {
            esp_err_t start=modem_start();
            if(start!=ESP_OK) {
                // One full power cycle before giving up the wake; each failure is journaled.
                char data[96];
                snprintf(data,sizeof(data),"{\"stage\":\"modem_start\",\"error\":%d,\"retry\":true}",(int)start);
                diagnostic_event("diagnostics",data);
                start=modem_recover(2)?ESP_OK:ESP_FAIL;
                if(start!=ESP_OK) {
                    snprintf(data,sizeof(data),"{\"stage\":\"modem_start\",\"error\":%d,\"retry\":false}",(int)start);
                    diagnostic_event("diagnostics",data);
                }
            }
            ready=start==ESP_OK;
            status_led_set(STATUS_LED_MODEM_ERROR,!ready);
        }
        ota_confirm_running(journal_ready && ready);
        uint64_t search_started=esp_timer_get_time();
        uint64_t deadline=search_started+(energy_reserve()?60000000:120000000);
        tracker_fix_t fix={0};bool found=false;
        if(ready) {
#ifdef TRACKER_TCALL
            poll_sms();
            uint64_t next_sms=esp_timer_get_time()+15000000;
#else
            uint64_t next_sms=0;
#endif
            while((uint64_t)esp_timer_get_time()<deadline) {
                sync_settings();
                if(read_fresh_fix(&fix)) {found=true;break;}
                if((uint64_t)esp_timer_get_time()>=next_sms) {
                    poll_sms();next_sms=esp_timer_get_time()+15000000;
                }
                vTaskDelay(pdMS_TO_TICKS(2000));
            }
        }
        gnss_search_ms=(unsigned)((esp_timer_get_time()-search_started)/1000);
        if(!found)gnss_failures++;
#ifndef TRACKER_TCALL
        if(ready)modem_gnss_search_finished(found);
#endif
        sample_battery();
        if(found)settle_fix(&fix);
        if(power_source==POWER_SOURCE_BATTERY) {
            battery_motion_observe(&battery_motion,found,fix.latitude,fix.longitude,fix.speed_kmh);
            energy_position(found,!battery_motion.moving_cycles,fix.latitude,fix.longitude,fix.speed_kmh);
            sample_battery();
        } else if(!found)energy_position(false,false,0,0,0);
        if(found) {
            record_position(&fix,true,false);
            if(power_motion_enabled(power_source,battery_level))found=follow_motion(&fix,&started);
        }
        record_battery(found);
        bool upload_due=power_source==POWER_SOURCE_EXTERNAL || upload_elapsed_s>=send_seconds;
        if(upload_due && power_source!=POWER_SOURCE_EXTERNAL)upload_retry.next_us=0;
        if(ready) {
            poll_sms();
            if(upload_due)send_pending();
        }
        // OTA and upload finish before this task can enter the sleep path.
        uint64_t next_sms=0;
        for(;;) {
            sync_settings();
            sample_battery();
            uint64_t now_us=esp_timer_get_time();
            config=runtime_config();
            if(!config.phones[0][0])commissioning=true;
            else if(commissioning) {
                commissioning=false;
                uint64_t configured_grace=now_us+120000000;
                if(configured_grace>(uint64_t)grace)grace=configured_grace;
            }
            power_cycle_action_t action=power_cycle_action(power_source,commissioning,now_us<(uint64_t)grace,
                now_us-started,cycle_seconds);
            if(action==POWER_CYCLE_SLEEP) {sleep_until_next_cycle(started);continue;}
            if(action==POWER_CYCLE_MEASURE) {
                if(power_should_sleep(power_source))
                    upload_elapsed_s=battery_upload_elapsed(upload_elapsed_s,now_us-started);
                break;
            }
            if(ready && now_us>=next_sms) {poll_sms();next_sms=esp_timer_get_time()+15000000;}
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        started=esp_timer_get_time();
    }
}
void app_main(void)
{
    gpio_deep_sleep_hold_dis();
    esp_err_t led_error=status_led_init(esp_reset_reason()!=ESP_RST_DEEPSLEEP);
    if(led_error!=ESP_OK)ESP_LOGE("status_led","Initialization failed: %s",esp_err_to_name(led_error));
    setenv("TZ","UTC0",1);tzset();
    ESP_ERROR_CHECK(nvs_flash_init());
    ota_boot_check();
    bootloader_random_enable();
    runtime_init();
    if(esp_sleep_get_wakeup_causes() & (1ULL<<ESP_SLEEP_WAKEUP_TIMER)) {
        runtime_resume_sleep(&retained_access);modem_resume_sleep(&retained_sms);
        if(retained_retry_magic==0x53505239) {upload_retry=retained_retry;upload_retry.next_us+=esp_timer_get_time();}
    } else {
        energy_reset();
        upload_elapsed_s=UINT32_MAX;
        battery_motion=(battery_motion_t){0};
    }
    gpio_hold_dis(GPIO_NUM_4);gpio_hold_dis(MODEM_DTR);
    sample_battery();
    journal_ready=journal_mount()==ESP_OK;
    status_led_set(STATUS_LED_STORAGE_ERROR,!journal_ready);
    nvs_handle_t diagnostic_cache;uint8_t previous_power=0;
    if(nvs_open("diagnostics",NVS_READONLY,&diagnostic_cache)==ESP_OK) {
        if(nvs_get_u8(diagnostic_cache,"power",&previous_power)==ESP_OK && previous_power<=POWER_SOURCE_EXTERNAL)saved_power=(power_source_t)previous_power;
        nvs_close(diagnostic_cache);
    }
    char boot_data[256];
    snprintf(boot_data,sizeof(boot_data),"{\"firmware\":\"%s\",\"board_id\":\"%s\",\"release\":%u,\"reset_reason\":%u,\"wakeup_causes\":%llu}",
        TRACKER_FIRMWARE_VERSION,TRACKER_BOARD_ID,TRACKER_FIRMWARE_RELEASE,(unsigned)esp_reset_reason(),(unsigned long long)esp_sleep_get_wakeup_causes());
    if(!journal_ready || !journal_append("device","boot",NULL,boot_data))
        ESP_LOGE("tracker","Boot journal write failed");
    storage_status();
    bootloader_random_disable();
    usb_console_start();
    ESP_LOGI("tracker","Firmware %s; board=%s; storage=%s; automatic power and OTA enabled",TRACKER_FIRMWARE_VERSION,TRACKER_BOARD_ID,journal_backend());
    if(xTaskCreate(modem_task,"modem",16384,NULL,4,NULL)!=pdPASS) abort();
    bool running=false;
    uint64_t stop_at=0;
    for(;;) {
        if(atomic_load(&preparing_sleep)) {
            if(running)tracker_ble_stop();
            atomic_store(&ble_stopped,true);
            vTaskDelete(NULL);
        }
        tracker_config_t config=runtime_config();
        if(config.bluetooth && !running) {
            esp_err_t error=tracker_ble_start();
            status_led_set(STATUS_LED_BLE_ERROR,error!=ESP_OK);
            if(error==ESP_OK)running=true;
            else ESP_LOGE("tracker","BLE start failed");
        }
        if(!config.bluetooth && running) {
            if(!stop_at) stop_at=esp_timer_get_time()/1000+2000;
            if((uint64_t)(esp_timer_get_time()/1000)>=stop_at) {tracker_ble_stop();running=false;stop_at=0;}
        } else stop_at=0;
        vTaskDelay(pdMS_TO_TICKS(250));
    }
}
