#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
enum { MUX_DATA=1, MUX_AT=2 };
bool cmux_prepare(void);
bool cmux_open(void);
void cmux_close(void);
bool cmux_active(void);
int cmux_read(unsigned channel,void *buf,size_t len,unsigned ms);
int cmux_write(unsigned channel,const void *buf,size_t len);
void cmux_escape(void);
