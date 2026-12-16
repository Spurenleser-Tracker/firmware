#pragma once
#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
esp_err_t cloud_init(void);
bool cloud_token(char *out,unsigned capacity);
bool cloud_key(uint8_t out[32]);
bool cloud_automatic(void);
bool cloud_registered(void);
bool cloud_claimed(void);
bool cloud_confirm(bool claimed);
const char *cloud_claim_code(void);
