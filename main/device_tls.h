#pragma once
#include <stddef.h>
#include <stdint.h>

void device_tls_close(void);
int device_tls_transfer(const char *server,const uint8_t *frame,size_t size,uint8_t *response,size_t capacity);
