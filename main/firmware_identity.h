#pragma once
#define TRACKER_CHIP "esp32"
#ifdef TRACKER_TCALL
#define TRACKER_BOARD_ID "lilygo_t_call_a7670_v1_0"
#define TRACKER_LAYOUT_ID "tcall_ota_4m_v1"
#define TRACKER_PROJECT_NAME "spurtrak_tcall_a7670_v10"
#define TRACKER_FIRMWARE_VERSION "0.13.8"
#define TRACKER_FIRMWARE_RELEASE 1308
#else
#define TRACKER_BOARD_ID "lilygo_t_sim7000g_20200415"
#define TRACKER_LAYOUT_ID "tracker_ota_v1"
#define TRACKER_PROJECT_NAME "spurtrak_tsim7000g_20200415"
#define TRACKER_FIRMWARE_VERSION "0.13.7"
#define TRACKER_FIRMWARE_RELEASE 1307
#endif

#include <stdint.h>
typedef struct {
    char magic[8];
    char board_id[48];
    char chip[16];
    char layout_id[32];
    uint32_t release;
} firmware_compatibility_t;
extern const firmware_compatibility_t tracker_firmware_compatibility;
