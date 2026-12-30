#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>
#include "esp_err.h"
#define ESP_TLS_VER_TLS_1_2 1
#define CONFIG_TRACKER_TLS_PORT 18443
typedef struct {int unused;} esp_tls_t;
typedef struct {int saved_session;} esp_tls_client_session_t;
typedef struct {
    int timeout_ms,tls_version;
    esp_err_t (*crt_bundle_attach)(void *);
    esp_tls_client_session_t *client_session;
} esp_tls_cfg_t;
esp_tls_t *esp_tls_init(void);
int esp_tls_conn_new_sync(const char *,int,int,const esp_tls_cfg_t *,esp_tls_t *);
int esp_tls_conn_destroy(esp_tls_t *);
ssize_t esp_tls_conn_read(esp_tls_t *,void *,size_t);
ssize_t esp_tls_conn_write(esp_tls_t *,const void *,size_t);
esp_tls_client_session_t *esp_tls_get_client_session(esp_tls_t *);
void esp_tls_free_client_session(esp_tls_client_session_t *);
void mbedtls_ssl_session_init(int *);
void mbedtls_ssl_session_free(int *);
int mbedtls_ssl_session_save(const int *,unsigned char *,size_t,size_t *);
int mbedtls_ssl_session_load(int *,const unsigned char *,size_t);
