idf_component_register(SRCS "usb_console.c" "cloud.c" "status_led.c" "status_led_policy.c" "firmware_identity.c" "ota.c" "ota_signature.c" "retry_policy.c" "settings_report.c" "battery.c" "power_policy.c" "energy_policy.c" "motion_policy.c" "app_main.c" "tracker.c" "storage.c" "journal.c" "flash_ring.c" "modem.c" "sms_pdu.c" "runtime.c" "ble_transport.c" "cellular.c" "cmux.c" "uploader.c" "upload_queue.c" "device_link.c" "device_tls.c" "telemetry.c" "telemetry.pb-c.c"
    INCLUDE_DIRS "."
    REQUIRES esp-tls protobuf-c app_update esp_app_format esp_adc esp_netif esp_event esp_http_client espressif__cjson esp_partition nvs_flash esp_timer esp_driver_uart esp_driver_gpio esp_driver_rmt esp_driver_spi
    esp_driver_sdspi fatfs sdmmc mbedtls esp_hw_support bootloader_support bt)

target_link_libraries(${COMPONENT_TARGET} "-u tracker_firmware_compatibility")

if(TRACKER_TCALL)
    if(NOT CONFIG_ESPTOOLPY_FLASHSIZE_4MB OR NOT CONFIG_PARTITION_TABLE_CUSTOM_FILENAME STREQUAL "partitions-tcall.csv")
        message(FATAL_ERROR "Wrong partition layout for T-Call")
    endif()
    target_compile_definitions(${COMPONENT_TARGET} PRIVATE TRACKER_TCALL=1 TRACKER_CMUX=1)
elseif(CONFIG_PARTITION_TABLE_CUSTOM_FILENAME STREQUAL "partitions-tcall.csv")
    message(FATAL_ERROR "T-Call partitions require TRACKER_TCALL")
endif()
