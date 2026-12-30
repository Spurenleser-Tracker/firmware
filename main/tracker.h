#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "power_policy.h"
#define TRACKER_VERSION 5
#define TRACKER_PHONES 5
#define TRACKER_GUESTS 8
#define TRACKER_PHONE_SIZE 17
#define TRACKER_COMMAND_SIZE 256

#define TRACKER_CONFIG_V3_FIELDS \
    uint32_t version; \
    uint32_t revision; \
    uint32_t record_seconds; \
    uint32_t send_seconds; \
    uint8_t bluetooth; \
    uint8_t roaming; \
    uint8_t reserved[2]; \
    char phones[TRACKER_PHONES][TRACKER_PHONE_SIZE]; \
    uint8_t salt[16]; \
    uint8_t pin_hash[32]; \
    char apn[64]; \
    char server[128]; \
    char apn_user[32]; \
    char apn_pass[32]; \
    uint8_t ble_key[32];

// Layout of version 3, kept to migrate stored settings without losing them.
typedef struct { TRACKER_CONFIG_V3_FIELDS } tracker_config_v3_t;
typedef struct {
    TRACKER_CONFIG_V3_FIELDS
    power_timing_t timing;
} tracker_config_t;

// Version 4 ended immediately before the moving battery interval.
#define TRACKER_CONFIG_V4_SIZE offsetof(tracker_config_t, timing.bat_moving_record)

typedef enum { CHANNEL_SMS, CHANNEL_BLE, CHANNEL_SERVER, CHANNEL_USB } tracker_channel_t;
typedef struct {
    tracker_channel_t channel;
    const char *phone;
    bool owner_authenticated;
} tracker_origin_t;

typedef bool (*tracker_save_fn)(const tracker_config_t *config);
typedef bool (*tracker_hash_fn)(const uint8_t salt[16], const char *pin, uint8_t out[32]);
typedef struct {
    char phone[TRACKER_PHONE_SIZE];
    uint64_t expires;
    uint64_t blocked_until;
    uint64_t prompt_after;
    unsigned failures;
} tracker_guest_t;
typedef struct {
    tracker_config_t config;
    tracker_guest_t guests[TRACKER_GUESTS];
    uint64_t auth_window;
    unsigned auth_attempts;
    bool automatic_power;
    bool external_power;
    int battery_mv, battery_percent;
    unsigned cycle_seconds, send_cycle_seconds;
    bool fix_valid;
    bool sd_ready;
    bool flash_ready;
    bool sim_ready;
    bool sms_ready;
    bool registered;
    uint64_t fix_at;
    double latitude, longitude;
    char utc[24];
    tracker_save_fn save;
    tracker_hash_fn hash;
} tracker_t;

void tracker_defaults(tracker_config_t *config);
void tracker_config_upgrade_v4(tracker_config_t *config);
bool tracker_config_valid(const tracker_config_t *config);
void tracker_config_upgrade(const tracker_config_v3_t *old, tracker_config_t *config);
void tracker_command(tracker_t *tracker, tracker_origin_t origin, uint64_t now_seconds,
                     const char *command, char *reply, size_t capacity);
