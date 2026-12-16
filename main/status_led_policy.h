#pragma once
#include <stdbool.h>
#include <stdint.h>

#define STATUS_LED_STARTUP_MS 180000ULL
#define STATUS_LED_ACK_MS 600ULL

typedef enum {
    STATUS_LED_NETWORK = 1U << 0,
    STATUS_LED_FIX = 1U << 1,
    STATUS_LED_BLUETOOTH = 1U << 2,
    STATUS_LED_OFFLINE = 1U << 3,
    STATUS_LED_OTA = 1U << 4,
    STATUS_LED_MODEM_ERROR = 1U << 5,
    STATUS_LED_STORAGE_ERROR = 1U << 6,
    STATUS_LED_BLE_ERROR = 1U << 7,
    STATUS_LED_OTA_ERROR = 1U << 8,
    STATUS_LED_UPLOAD_ERROR = 1U << 9
} status_led_flag_t;

typedef struct {
    unsigned flags;
    bool external_power, battery_power, cold_start, sleeping;
    int battery_percent;
    uint64_t started_ms, fix_ms, ack_until_ms;
} status_led_state_t;

typedef struct {uint8_t red, green, blue;} status_led_rgb_t;
status_led_rgb_t status_led_color(const status_led_state_t *state, uint64_t now_ms);
