idf_component_register(SRCS "diagnostics.c" INCLUDE_DIRS "."
    REQUIRES esp_driver_uart esp_driver_gpio esp_psram spi_flash esp_wifi esp_event nvs_flash esp_timer bt)
