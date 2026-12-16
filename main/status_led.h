#pragma once
#include "esp_err.h"
#include "status_led_policy.h"

esp_err_t status_led_init(bool cold_start);
void status_led_set(status_led_flag_t flag, bool enabled);
void status_led_power(bool external, bool battery, int percent);
void status_led_fix(void);
void status_led_acknowledged(void);
void status_led_sleep(void);
