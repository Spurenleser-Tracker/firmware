#include "status_led.h"
#include "ble_transport.h"
#include "runtime.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

// UUIDs are encoded little-endian for NimBLE.
static const ble_uuid128_t service_uuid=BLE_UUID128_INIT(0x01,0x00,0x7c,0x32,0xc0,0x91,0x46,0x99,0xa9,0x4a,0x32,0x93,0x00,0x00,0x71,0x7d);
static const ble_uuid128_t command_uuid=BLE_UUID128_INIT(0x01,0x00,0x7c,0x32,0xc0,0x91,0x46,0x99,0xa9,0x4a,0x32,0x93,0x01,0x00,0x71,0x7d);
static const ble_uuid128_t response_uuid=BLE_UUID128_INIT(0x01,0x00,0x7c,0x32,0xc0,0x91,0x46,0x99,0xa9,0x4a,0x32,0x93,0x02,0x00,0x71,0x7d);
static const char device_name[]="Spurenleser";
_Static_assert(sizeof(device_name)-1+2<=BLE_HS_ADV_MAX_SZ,"BLE name must fit in the scan response");
static uint8_t address_type;
static uint16_t connection=BLE_HS_CONN_HANDLE_NONE;
static bool active;
static uint32_t generation;
static char input[512],output[512];
static size_t input_used;
static portMUX_TYPE mux=portMUX_INITIALIZER_UNLOCKED;
typedef struct {uint32_t generation; char line[512];} request_t;
static QueueHandle_t requests;
void ble_store_config_init(void);
static int event(struct ble_gap_event *event,void *arg);
static void advertise(void)
{
    if(!active) return;
    struct ble_hs_adv_fields fields={0};
    fields.flags=BLE_HS_ADV_F_DISC_GEN|BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128=(ble_uuid128_t *)&service_uuid;fields.num_uuids128=1;fields.uuids128_is_complete=1;
    if(ble_gap_adv_set_fields(&fields)) return;
    struct ble_hs_adv_fields scan={0};
    scan.name=(const uint8_t *)device_name;scan.name_len=sizeof(device_name)-1;scan.name_is_complete=1;
    if(ble_gap_adv_rsp_set_fields(&scan)) return;
    struct ble_gap_adv_params params={.conn_mode=BLE_GAP_CONN_MODE_UND,.disc_mode=BLE_GAP_DISC_MODE_GEN};
    ble_gap_adv_start(address_type,NULL,BLE_HS_FOREVER,&params,event,NULL);
}
static int event(struct ble_gap_event *ev,void *arg)
{
    (void)arg;
    switch(ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        if(ev->connect.status) {advertise();break;}
        portENTER_CRITICAL(&mux);
        connection=ev->connect.conn_handle;generation++;input_used=0;output[0]=0;
        portEXIT_CRITICAL(&mux);
        status_led_set(STATUS_LED_BLUETOOTH,true);
        ble_gap_security_initiate(connection);
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        portENTER_CRITICAL(&mux);
        connection=BLE_HS_CONN_HANDLE_NONE;generation++;input_used=0;output[0]=0;
        portEXIT_CRITICAL(&mux);
        status_led_set(STATUS_LED_BLUETOOTH,false);
        advertise();break;
    case BLE_GAP_EVENT_REPEAT_PAIRING:
        // Bonding encrypts transport; the independent application key authorizes commands.
        {
            struct ble_gap_conn_desc desc;
            if (!ble_gap_conn_find(ev->repeat_pairing.conn_handle, &desc)) {
                ble_store_util_delete_peer(&desc.peer_id_addr);
                return BLE_GAP_REPEAT_PAIRING_RETRY;
            }
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }
    default:break;
    }
    return 0;
}
static int access_gatt(uint16_t conn,uint16_t attr,struct ble_gatt_access_ctxt *ctx,void *arg)
{
    (void)conn;(void)attr;(void)arg;
    if(ctx->op==BLE_GATT_ACCESS_OP_READ_CHR) {
        char copy[512];
        portENTER_CRITICAL(&mux);strcpy(copy,output);portEXIT_CRITICAL(&mux);
        return os_mbuf_append(ctx->om,copy,strlen(copy)) ? BLE_ATT_ERR_INSUFFICIENT_RES:0;
    }
    if(ctx->op!=BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;
    char chunk[512];uint16_t size=0;
    if(ble_hs_mbuf_to_flat(ctx->om,chunk,sizeof(chunk),&size)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    for(unsigned i=0;i<size;i++) {
        unsigned char c=chunk[i];
        if(c=='\n') {
            input[input_used]=0;
            request_t request={.generation=generation};
            strcpy(request.line,input);input_used=0;
            if(xQueueSend(requests,&request,0)!=pdTRUE) return BLE_ATT_ERR_INSUFFICIENT_RES;
        } else if(c>=32 && c<=126 && input_used<sizeof(input)-1) input[input_used++]=(char)c;
        else {input_used=0;return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;}
    }
    return 0;
}
static const struct ble_gatt_svc_def services[]={
    {.type=BLE_GATT_SVC_TYPE_PRIMARY,.uuid=&service_uuid.u,
     .characteristics=(struct ble_gatt_chr_def[]){
         {.uuid=&command_uuid.u,.access_cb=access_gatt,.flags=BLE_GATT_CHR_F_WRITE|BLE_GATT_CHR_F_WRITE_ENC},
         {.uuid=&response_uuid.u,.access_cb=access_gatt,.flags=BLE_GATT_CHR_F_READ|BLE_GATT_CHR_F_READ_ENC},
         {0}}}, {0}};
static void worker(void *arg)
{
    (void)arg;request_t req;
    for(;;) if(xQueueReceive(requests,&req,portMAX_DELAY)==pdTRUE) {
        uint32_t current;bool connected;
        portENTER_CRITICAL(&mux);current=generation;connected=connection!=BLE_HS_CONN_HANDLE_NONE;portEXIT_CRITICAL(&mux);
        if(req.generation!=current || !connected) continue;
        unsigned id;int offset=0;
        if(sscanf(req.line,"%u %n",&id,&offset)!=1 || !offset) continue;
        char result[480],framed[512];
        runtime_ble(req.generation,req.line+offset,result,sizeof(result));
        ESP_LOGI("ble", "Command completed; stack minimum free=%u bytes", (unsigned)uxTaskGetStackHighWaterMark(NULL));
        snprintf(framed,sizeof(framed),"%u %s",id,result);
        portENTER_CRITICAL(&mux);
        if(generation==req.generation) strcpy(output,framed);
        portEXIT_CRITICAL(&mux);
    }
}
static void sync_host(void)
{
    if(!ble_hs_util_ensure_addr(0) && !ble_hs_id_infer_auto(0,&address_type)) advertise();
}
static void host_task(void *arg)
{
    (void)arg;nimble_port_run();nimble_port_freertos_deinit();
}
esp_err_t tracker_ble_start(void)
{
    if(active) return ESP_OK;
    if(!requests) {
        requests=xQueueCreate(4,sizeof(request_t));
        if(!requests || xTaskCreate(worker,"ble_commands",12288,NULL,4,NULL)!=pdPASS) return ESP_ERR_NO_MEM;
    }
    esp_err_t err=nimble_port_init();if(err!=ESP_OK) return err;
    active=true;
    ble_hs_cfg.sync_cb=sync_host;
    ble_hs_cfg.sm_io_cap=BLE_HS_IO_NO_INPUT_OUTPUT;
    ble_hs_cfg.sm_bonding=1;ble_hs_cfg.sm_sc=1;
    ble_hs_cfg.sm_our_key_dist=BLE_SM_PAIR_KEY_DIST_ENC|BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist=BLE_SM_PAIR_KEY_DIST_ENC|BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.store_status_cb=ble_store_util_status_rr;
    ble_svc_gap_init();ble_svc_gatt_init();
    ble_svc_gap_device_name_set(device_name);
    if(ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services)) return ESP_FAIL;
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
    return ESP_OK;
}
void tracker_ble_stop(void)
{
    if(!active) return;
    active=false;ble_gap_adv_stop();
    status_led_set(STATUS_LED_BLUETOOTH,false);
    status_led_set(STATUS_LED_BLE_ERROR,false);
    if(connection!=BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(connection,BLE_ERR_REM_USER_CONN_TERM);
    if(nimble_port_stop()==0) nimble_port_deinit();
}
