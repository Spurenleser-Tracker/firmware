#include "device_tls.h"
#include "esp_tls.h"
#include "esp_crt_bundle.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static esp_tls_t tls;
static esp_tls_client_session_t session={42};
static unsigned connections,offers,written,read_offset;
static time_t clock_s=1800000000;
static bool stale,oversized,reject;
static const uint8_t frame[]={0,3,1,0,2};

int64_t esp_timer_get_time(void){return 1;}
time_t test_clock(time_t *out){(void)out;return clock_s;}
void test_log(const char *tag,const char *format,...){(void)tag;(void)format;}
void mbedtls_ssl_session_init(int *s){*s=0;}
void mbedtls_ssl_session_free(int *s){*s=0;}
int mbedtls_ssl_session_save(const int *s,unsigned char *out,size_t cap,size_t *size)
{
    assert(cap>=1);out[0]=*s;*size=1;return 0;
}
int mbedtls_ssl_session_load(int *s,const unsigned char *data,size_t size)
{
    assert(size==1);*s=data[0];return 0;
}
esp_tls_client_session_t *esp_tls_get_client_session(esp_tls_t *c){assert(c==&tls);return &session;}
void esp_tls_free_client_session(esp_tls_client_session_t *s){assert(s==&session);}
esp_err_t esp_crt_bundle_attach(void *p){(void)p;return ESP_OK;}
esp_tls_t *esp_tls_init(void){return &tls;}
int esp_tls_conn_destroy(esp_tls_t *c){assert(c==&tls);written=read_offset=0;return 0;}
int esp_tls_conn_new_sync(const char *host,int len,int port,const esp_tls_cfg_t *cfg,esp_tls_t *c)
{
    assert(c==&tls && cfg->crt_bundle_attach==esp_crt_bundle_attach && cfg->tls_version==ESP_TLS_VER_TLS_1_2);
    assert(port==18443 && (int)strlen(host)==len && (!strcmp(host,"a.test") || !strcmp(host,"b.test")));
    connections++;
    if(cfg->client_session){assert(cfg->client_session->saved_session==42);offers++;}
    return reject?-1:1;
}
ssize_t esp_tls_conn_write(esp_tls_t *c,const void *bytes,size_t size)
{
    assert(c==&tls && size==sizeof(frame)-written && *(const uint8_t *)bytes==frame[written]);
    written++;
    return 1;
}
ssize_t esp_tls_conn_read(esp_tls_t *c,void *buffer,size_t size)
{
    assert(c==&tls && size && written==sizeof(frame));
    if(stale){stale=false;return 0;}
    *(uint8_t *)buffer=oversized?255:frame[read_offset];
    if(++read_offset==sizeof(frame))read_offset=written=0;
    return 1;
}
static int send_frame(const char *server)
{
    uint8_t response[3];
    int n=device_tls_transfer(server,frame,sizeof(frame),response,sizeof(response));
    if(n>=0)assert(n==3 && !memcmp(response,frame+2,3));
    return n;
}
int main(void)
{
    const char *a="https://a.test:443/base",*b="https://b.test";
    assert(send_frame(a)==3 && send_frame(a)==3 && connections==1 && offers==0);
    stale=true;
    assert(send_frame(a)==3 && connections==2 && offers==1);
    device_tls_close();
    assert(send_frame(a)==3 && connections==3 && offers==2);
    assert(send_frame(b)==3 && connections==4 && offers==2);
    device_tls_close();
    clock_s+=3600;
    assert(send_frame(b)==3 && connections==5 && offers==2);
    device_tls_close();
    reject=true;
    assert(send_frame(b)<0 && offers==3);
    reject=false;
    assert(send_frame(b)==3 && offers==3);
    device_tls_close();
    oversized=true;
    assert(send_frame(a)<0);
    assert(send_frame("http://a.test")<0 && send_frame("https://a.test@b.test")<0);
    puts("PASS: TLS short reads/writes, idle reconnect, scoped session, expiry, failed handshake, frame limits");
}
