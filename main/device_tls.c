#include "device_tls.h"
#include "esp_attr.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_tls.h"
#include "mbedtls/platform_util.h"
#include <string.h>
#include <time.h>

static esp_tls_t *connection;
static char connected_server[128];
static RTC_DATA_ATTR struct {
    char server[128];
    time_t issued;
    size_t size;
    uint8_t bytes[3072];
} ticket;

void device_tls_close(void)
{
    if(connection)esp_tls_conn_destroy(connection);
    connection=NULL;
    connected_server[0]=0;
}

static void clear_ticket(void)
{
    mbedtls_platform_zeroize(&ticket,sizeof(ticket));
}

static bool connect_server(const char *server)
{
    if(connection && !strcmp(connected_server,server))return true;
    device_tls_close();
    if(strncmp(server,"https://",8) || strlen(server)>=sizeof(connected_server) || strpbrk(server,"@?#\\ \r\n\t"))return false;
    const char *name=server+8;
    size_t length=strcspn(name,":/");
    if(!length || strspn(name,"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-")!=length)return false;
    char host[128];
    memcpy(host,name,length);
    host[length]=0;
    time_t now=time(NULL);
    if(!ticket.size || ticket.size>sizeof(ticket.bytes) || strncmp(ticket.server,server,sizeof(ticket.server)) ||
       now<ticket.issued || now-ticket.issued>=3600)clear_ticket();
    esp_tls_cfg_t options={.timeout_ms=25000,.crt_bundle_attach=esp_crt_bundle_attach,.tls_version=ESP_TLS_VER_TLS_1_2};
    esp_tls_client_session_t saved;
    mbedtls_ssl_session_init(&saved.saved_session);
    if(ticket.size && !mbedtls_ssl_session_load(&saved.saved_session,ticket.bytes,ticket.size))options.client_session=&saved;
    int64_t start=esp_timer_get_time();
    connection=esp_tls_init();
    bool ok=connection && esp_tls_conn_new_sync(host,length,CONFIG_TRACKER_TLS_PORT,&options,connection)==1;
    mbedtls_ssl_session_free(&saved.saved_session);
    ESP_LOGI("device_tls","connect_ms=%lld offered_session=%d ok=%d",(long long)((esp_timer_get_time()-start)/1000),
        options.client_session!=NULL,ok);
    if(!ok) {
        clear_ticket();
        device_tls_close();
        return false;
    }
    strcpy(connected_server,server);
    time_t issued=options.client_session?ticket.issued:now;
    clear_ticket();
    esp_tls_client_session_t *session=esp_tls_get_client_session(connection);
    if(session) {
        size_t written=0;
        if(!mbedtls_ssl_session_save(&session->saved_session,ticket.bytes,sizeof(ticket.bytes),&written)) {
            strcpy(ticket.server,server);
            ticket.issued=issued;
            ticket.size=written;
        } else clear_ticket();
        esp_tls_free_client_session(session);
    }
    return true;
}

static bool read_exact(uint8_t *buffer,size_t size,int64_t deadline)
{
    while(size) {
        if(esp_timer_get_time()>=deadline)return false;
        ssize_t n=esp_tls_conn_read(connection,buffer,size);
        if(n<=0)return false;
        buffer+=n;
        size-=n;
    }
    return true;
}

static bool transfer(const uint8_t *frame,size_t size,uint8_t *response,size_t capacity,int *received)
{
    int64_t deadline=esp_timer_get_time()+25000000;
    while(size) {
        if(esp_timer_get_time()>=deadline)return false;
        ssize_t n=esp_tls_conn_write(connection,frame,size);
        if(n<=0)return false;
        frame+=n;
        size-=n;
    }
    uint8_t prefix[2];
    if(!read_exact(prefix,sizeof(prefix),deadline))return false;
    size_t length=((size_t)prefix[0]<<8)|prefix[1];
    if(!length || length>capacity || !read_exact(response,length,deadline))return false;
    *received=(int)length;
    return true;
}

int device_tls_transfer(const char *server,const uint8_t *frame,size_t size,uint8_t *response,size_t capacity)
{
    // A mobile network may have discarded the idle socket. Replaying a frame is idempotent.
    bool reused=connection && !strcmp(connected_server,server);
    for(int attempt=0;attempt<=(int)reused;attempt++) {
        int received;
        if(!connect_server(server))break;
        if(transfer(frame,size,response,capacity,&received))return received;
        device_tls_close();
    }
    return -1;
}
