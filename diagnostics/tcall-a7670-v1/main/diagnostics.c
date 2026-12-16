#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "esp_chip_info.h"
#include "esp_event.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_psram.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "nvs_flash.h"
#include "nmea.h"
#include "settle.h"

static const char *TAG = "DIAG";
static unsigned failures;
static char response[4096];
static const uart_port_t MODEM_UART = UART_NUM_1;

static bool check(const char *test, esp_err_t err)
{
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "PASS %s", test);
        return true;
    }
    ++failures;
    ESP_LOGE(TAG, "FAIL %s: %s", test, esp_err_to_name(err));
    return false;
}

static void memory_test(void)
{
    esp_chip_info_t chip;
    esp_chip_info(&chip);
    ESP_LOGI(TAG, "IDF=%s cores=%d revision=%d reset_reason=%d",
             esp_get_idf_version(), chip.cores, chip.revision, esp_reset_reason());
    uint32_t flash_size = 0;
    if (check("flash identification", esp_flash_get_size(NULL, &flash_size))) {
        ESP_LOGI(TAG, "Flash=%" PRIu32 " bytes", flash_size);
        check("expected 4 MiB flash", flash_size == 4 * 1024 * 1024 ? ESP_OK : ESP_FAIL);
    }
    size_t psram = esp_psram_is_initialized() ? esp_psram_get_size() : 0;
    ESP_LOGI(TAG, "Physical PSRAM=%u bytes; heap-accessible PSRAM=%u bytes",
             (unsigned)psram, (unsigned)heap_caps_get_total_size(MALLOC_CAP_SPIRAM));
    check("expected 8 MiB PSRAM", psram == 8 * 1024 * 1024 ? ESP_OK : ESP_FAIL);
    size_t count = 1024 * 1024 / sizeof(uint32_t);
    uint32_t *buffer = heap_caps_malloc(count * sizeof(*buffer), MALLOC_CAP_SPIRAM);
    if (!check("allocate 1 MiB PSRAM test buffer", buffer ? ESP_OK : ESP_ERR_NO_MEM)) {
        return;
    }
    bool passed = true;
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < count; ++i) {
            buffer[i] = ((uint32_t)i * 2654435761U) ^ (pass ? 0xAAAAAAAAU : 0x55555555U);
        }
        for (size_t i = 0; i < count; ++i) {
            uint32_t expected = ((uint32_t)i * 2654435761U) ^ (pass ? 0xAAAAAAAAU : 0x55555555U);
            if (buffer[i] != expected) {
                passed = false;
                break;
            }
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    free(buffer);
    check("PSRAM two-pattern read/write, 1 MiB", passed ? ESP_OK : ESP_FAIL);
}

static void wifi_test(void)
{
    if (!check("NVS init", nvs_flash_init())) return;
    if (!check("network stack init", esp_netif_init())) return;
    if (!check("event loop init", esp_event_loop_create_default())) return;
    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    if (!check("Wi-Fi init", esp_wifi_init(&config))) return;
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    if (check("Wi-Fi start", esp_wifi_start())) {
        wifi_scan_config_t scan = {.scan_type = WIFI_SCAN_TYPE_PASSIVE};
        if (check("Wi-Fi passive scan", esp_wifi_scan_start(&scan, true))) {
            uint16_t count = 0;
            ESP_ERROR_CHECK(esp_wifi_scan_get_ap_num(&count));
            ESP_LOGI(TAG, "Wi-Fi visible AP count=%u; SSIDs not logged", count);
            if (!count) ESP_LOGW(TAG, "UNVERIFIED Wi-Fi reception: no access points found");
            esp_wifi_clear_ap_list();
        }
        ESP_ERROR_CHECK(esp_wifi_stop());
    }
    ESP_ERROR_CHECK(esp_wifi_deinit());
}

static TaskHandle_t scan_waiter;
static unsigned reports;

static int scan_event(struct ble_gap_event *event, void *arg)
{
    if (event->type == BLE_GAP_EVENT_DISC) ++reports;
    if (event->type == BLE_GAP_EVENT_DISC_COMPLETE) {
        xTaskNotify(scan_waiter, 1, eSetValueWithOverwrite);
    }
    return 0;
}

static void start_scan(void)
{
    struct ble_gap_disc_params params = {.passive = 1};
    if (ble_hs_util_ensure_addr(0) ||
        ble_gap_disc(BLE_OWN_ADDR_PUBLIC, 6000, &params, scan_event, NULL)) {
        xTaskNotify(scan_waiter, 2, eSetValueWithOverwrite);
    }
}

static void ble_host(void *arg)
{
    nimble_port_run();
    nimble_port_freertos_deinit();
}

static void bluetooth_test(void)
{
    scan_waiter = xTaskGetCurrentTaskHandle();
    if (!check("BLE init", nimble_port_init())) return;
    ble_hs_cfg.sync_cb = start_scan;
    nimble_port_freertos_init(ble_host);
    uint32_t result = 0;
    xTaskNotifyWait(0, UINT32_MAX, &result, pdMS_TO_TICKS(12000));
    if (check("BLE passive scan", result == 1 ? ESP_OK : ESP_FAIL)) {
        ESP_LOGI(TAG, "BLE advertising reports=%u", reports);
        if (!reports) ESP_LOGW(TAG, "UNVERIFIED BLE reception");
    }
    if (!nimble_port_stop()) nimble_port_deinit();
}

static bool at(const char *command, unsigned timeout_ms, bool log_response)
{
    uart_flush_input(MODEM_UART);
    uart_write_bytes(MODEM_UART, command, strlen(command));
    uart_write_bytes(MODEM_UART, "\r\n", 2);
    size_t used = 0;
    response[0] = 0;
    int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    while (esp_timer_get_time() < deadline && used < sizeof(response) - 1) {
        int got = uart_read_bytes(MODEM_UART, response + used, sizeof(response) - used - 1, pdMS_TO_TICKS(100));
        if (got > 0) {
            used += got;
            response[used] = 0;
            if (strstr(response, "\r\nOK\r\n") || strstr(response, "ERROR")) break;
        }
    }
    if (log_response && strchr(response, '$')) {
        ESP_LOGI(TAG, "%s => %s", command, strstr(response, "\r\nOK\r\n") ? "OK" : "no OK");
    } else if (log_response) ESP_LOGI(TAG, "%s => %s", command, used ? response : "TIMEOUT");
    return strstr(response, "\r\nOK\r\n") != NULL;
}

static bool probe_modem(void)
{
    return at("AT", 500, false) || at("AT", 500, false);
}

static bool wait_gnss_ready(void)
{
    // READY may arrive in the same UART read as OK.
    int64_t deadline = esp_timer_get_time() + 30000000;
    size_t used = strlen(response);
    while (!strstr(response, "+CGNSSPWR: READY")) {
        if (esp_timer_get_time() >= deadline) return false;
        if (used == sizeof(response) - 1) return false;
        int n = uart_read_bytes(MODEM_UART, response + used, sizeof(response) - 1 - used, pdMS_TO_TICKS(200));
        if (n > 0) {
            used += n;
            response[used] = 0;
        }
    }
    return true;
}

static void log_aid_info(const char *line)
{
    const char *aid = strstr(line, "$AIDINFO,");
    if (aid) ESP_LOGI(TAG, "%.*s", (int)strcspn(aid, "\r\n"), aid);
}

static void satellite_snapshot(nmea_stats_t *stats)
{
    if (!at("AT+CGNSSPORTSWITCH?", 2000, false)) return;
    const char *ports = strstr(response, "+CGNSSPORTSWITCH:");
    int parsed, raw;
    if (!ports || sscanf(ports, "+CGNSSPORTSWITCH: %d,%d", &parsed, &raw) != 2) return;
    char command[48];
    snprintf(command, sizeof(command), "AT+CGNSSPORTSWITCH=%d,1", parsed);
    if (!raw && !at(command, 2000, true)) return;
    if (at("AT+CGNSSTST=1", 2000, true)) {
        // AIDINFO can precede OK or arrive asynchronously in the NMEA stream.
        if (at("AT+CGNSSCMD=\"$AIDINFO\"", 2000, true) ||
            at("AT+CGNSSCMD=0,\"$AIDINFO\"", 2000, true)) log_aid_info(response);
        else ESP_LOGW(TAG, "AIDINFO request failed");
        int64_t end = esp_timer_get_time() + 3000000;
        size_t used = 0;
        while (esp_timer_get_time() < end) {
            char c;
            if (uart_read_bytes(MODEM_UART, &c, 1, pdMS_TO_TICKS(100)) != 1) continue;
            if (c == '$') used = 0;
            if (c == '\n' || c == '\r') {
                response[used] = 0;
                if (!strncmp(response, "$AIDINFO,", 9)) log_aid_info(response);
                else if (valid_sentence(response)) {
                    if (!strncmp(response + 3, "GSV,", 4) || !strncmp(response + 3, "GSA,", 4)) ESP_LOGI(TAG, "%s", response);
                    else {
#ifdef CONFIG_DIAG_LOG_POSITION
                        if (!strncmp(response + 3, "GGA,", 4) || !strncmp(response + 3, "RMC,", 4))
                            ESP_LOGI(TAG, "%s", response);
#endif
                        record_position(response, stats);
                    }
                }
                used = 0;
            } else if (used < sizeof(response) - 1) {
                response[used++] = c;
            }
        }
        ESP_LOGI(TAG, "NMEA totals GGA=%u RMC=%u valid=%u", stats->gga, stats->rmc, stats->fixes);
        at("AT+CGNSSTST=0", 2000, true);
    }
    snprintf(command, sizeof(command), "AT+CGNSSPORTSWITCH=%d,0", parsed);
    if (!raw) at(command, 2000, true);
}

static void request_assistance(void)
{
    if (!at("AT+CPIN?", 2000, true) || !strstr(response, "READY")) return;
    at("AT+CEREG?", 2000, true);
    at("AT+CGATT?", 2000, true);
    at("AT+CGACT?", 2000, true);

    if (!at("AT+CAGPS", 10000, true)) return;

    // OK only acknowledges the command. The download result arrives separately.
    int64_t deadline = esp_timer_get_time() + 20000000;
    size_t used = strlen(response);
    while (esp_timer_get_time() < deadline && used < sizeof(response) - 1) {
        char *result = strstr(response, "+CAGPS:");
        if (!result) result = strstr(response, "+AGPS:");
        if (result && strchr(result, '\n')) {
            ESP_LOGI(TAG, "Assistance result %.*s", (int)strcspn(result, "\r\n"), result);
            return;
        }
        int n = uart_read_bytes(MODEM_UART, response + used, sizeof(response) - 1 - used, pdMS_TO_TICKS(250));
        if (n > 0) {
            used += n;
            response[used] = 0;
        }
    }
    ESP_LOGW(TAG, "Assistance download unconfirmed");
}

static int select_test(int original)
{
    char input[4] = {0};
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_0, 256, 0, 0, NULL, 0));
    ESP_LOGI(TAG, "USB test window: send A0 or U0, replace 0 with mode 1-4 if needed");
    int n = uart_read_bytes(UART_NUM_0, input, 3, pdMS_TO_TICKS(3000));
    ESP_ERROR_CHECK(uart_driver_delete(UART_NUM_0));
    if (n != 3 || input[2] != '\n' || (input[0] != 'A' && input[0] != 'U') ||
        input[1] < '0' || input[1] > '4') return 0;
    int mode = input[1] - '0';
    if (mode && mode != original) {
        if (!original) return 0;
        char command[32];
        snprintf(command, sizeof(command), "AT+CGNSSMODE=%d", mode);
        if (!at(command, 5000, true)) return 0;
        at("AT+CGNSSMODE?", 2000, true);
    }
    if (input[0] == 'A') request_assistance();
    return mode && mode != original ? original : 0;
}

static void modem_test(void)
{
    uart_config_t config = {
        .baud_rate = 115200, .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE, .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE, .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_ERROR_CHECK(uart_driver_install(MODEM_UART, 4096, 0, 0, NULL, 0));
    ESP_ERROR_CHECK(uart_param_config(MODEM_UART, &config));
    ESP_ERROR_CHECK(uart_set_pin(MODEM_UART, 26, 25, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(gpio_set_direction(GPIO_NUM_14, GPIO_MODE_OUTPUT));
    ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_14, 0));
    bool alive = probe_modem();
    if (!alive) {
        ESP_LOGI(TAG, "Modem silent; applying one PWRKEY pulse on GPIO4");
        ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_4, 0));
        ESP_ERROR_CHECK(gpio_set_direction(GPIO_NUM_4, GPIO_MODE_OUTPUT));
        ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_4, 1));
        vTaskDelay(pdMS_TO_TICKS(1000));
        ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_4, 0));
        for (int i = 0; i < 10 && !alive; ++i) {
            vTaskDelay(pdMS_TO_TICKS(500));
            alive = probe_modem();
        }
    }
    if (!check("modem UART", alive ? ESP_OK : ESP_FAIL)) return;
    at("ATE0", 1000, false);
    bool identified = at("AT+SIMCOMATI", 2000, false) && strstr(response, "A7670E");
    if (!check("A7670E", identified ? ESP_OK : ESP_FAIL)) return;
    at("AT+CGMM", 2000, true);
    at("AT+CPIN?", 2000, true);
    at("AT+CFUN?", 2000, true);
    at("AT+CSQ", 2000, true);
    at("AT+CPSI?", 2000, true);
    bool aux_off = at("AT+CVAUXS?", 2000, true) && strstr(response, "+CVAUXS: 0");
    bool nominal = at("AT+CVAUXV?", 2000, true) && strstr(response, "+CVAUXV: 2800");
    bool running = at("AT+CGNSSPWR?", 2000, true) && strstr(response, "+CGNSSPWR: 1");
    bool hot_start = running ? strstr(response, "+CGNSSPWR: 1,1") != NULL :
                               at("AT+CGNSSPWR=1,1", 5000, true);
    if (!running && !hot_start && !check("GNSS start", at("AT+CGNSSPWR=1", 5000, true) ? ESP_OK : ESP_FAIL)) return;
    if (running) ESP_LOGI(TAG, "GNSS already powered");
    else if (wait_gnss_ready()) ESP_LOGI(TAG, "GNSS READY received");
    else ESP_LOGW(TAG, "GNSS READY timeout, checking data directly");
    // V1.0 feeds the active GPS antenna from VDD_AUX through R18 and L6.
    bool restore_aux = aux_off && nominal && at("AT+CVAUXS=1", 2000, true);
    at("AT+CVAUXS?", 2000, true);
    at("AT+CGNSSPWR?", 2000, true);
    at("AT+CGNSSMODE=?", 2000, true);
    int original = 0;
    if (at("AT+CGNSSMODE?", 2000, true)) {
        const char *mode = strstr(response, "+CGNSSMODE:");
        if (mode) sscanf(mode, "+CGNSSMODE: %d", &original);
    }
    int restore_mode = select_test(original);
    settle_t settled = {0};
    int64_t first = 0;
    bool confirmed = false;
    nmea_stats_t stats = {0};
    unsigned samples = 0, fixes = 0, empty = 0;
    const int64_t deadline = esp_timer_get_time() + 900000000;
    for (int i = 0; esp_timer_get_time() < deadline; ++i) {
        unsigned before = samples;
        if (at("AT+CGNSSINFO", 2000, false)) {
            const char *info = strstr(response, "+CGNSSINFO:");
            if (info) {
                ++samples;
                int mode = 0;
                if (sscanf(info, "+CGNSSINFO: %d", &mode) != 1) ++empty;
                if ((mode == 2 || mode == 3)
                    && (strstr(info, ",N,") || strstr(info, ",S,"))
                    && (strstr(info, ",E,") || strstr(info, ",W,"))) {
                    ++fixes;
                    int64_t now = esp_timer_get_time();
                    if (!first) first = now;
                    if (mode == 3 && now - first >= 10000000 && !settled.ready) {
                        const char *data = info + strlen("+CGNSSINFO:");
                        while (*data == ' ') ++data;
                        settle_sample(&settled, data);
                    } else if (mode != 3) settled.count = 0;
#ifdef CONFIG_DIAG_LOG_POSITION
                    ESP_LOGI(TAG, "%s", info);
#endif
                }
                ESP_LOGI(TAG, "GNSS sample=%u mode=%d fixes=%u", samples, mode, fixes);
            }
        }
        if (samples == before) {
            ESP_LOGW(TAG, "Missing GNSS reply, checking modem");
            if (!at("AT", 1000, true)) {
                check("modem still responding", ESP_ERR_TIMEOUT);
                break;
            }
        }
        if (settled.ready) {
            unsigned before_nmea = stats.fixes;
            satellite_snapshot(&stats);
            confirmed = stats.fixes > before_nmea;
            if (confirmed) break;
            settled = (settle_t){0};
        } else if (i % (first ? 60 : 12) == 1) satellite_snapshot(&stats);
        if (!samples && i == 2) break;
        vTaskDelay(pdMS_TO_TICKS(first ? 1000 : 5000));
    }
    if (samples && !confirmed) satellite_snapshot(&stats);
    if (confirmed) {
        ESP_LOGI(TAG, "Settled 5 fixes HDOP<=2 radius=%.1fm", settled.radius);
#ifdef CONFIG_DIAG_LOG_POSITION
        ESP_LOGI(TAG, "Median latitude=%.7f longitude=%.7f", settled.result.lat, settled.result.lon);
#endif
    } else ESP_LOGW(TAG, "No settled position");
    check("GNSS replies", samples ? ESP_OK : ESP_FAIL);
    ESP_LOGI(TAG, "GNSS AT replies=%u empty_mode=%u fixes=%u NMEA valid=%u", samples, empty, fixes, stats.fixes);
    if (!stats.gga && !stats.rmc) ESP_LOGW(TAG, "No GGA/RMC sentences");
    if (!fixes && !stats.fixes) ESP_LOGW(TAG, "UNVERIFIED satellite fix");
    else if (!fixes || !stats.fixes) ESP_LOGW(TAG, "Position confirmed by only one data source");
    else ESP_LOGI(TAG, "Position confirmed by AT and NMEA");
    if (restore_mode) {
        char command[32];
        snprintf(command, sizeof(command), "AT+CGNSSMODE=%d", restore_mode);
        check("restore GNSS mode", at(command, 5000, true) ? ESP_OK : ESP_FAIL);
        at("AT+CGNSSMODE?", 2000, true);
    }
    if (restore_aux) check("restore antenna supply", at("AT+CVAUXS=0", 2000, true) ? ESP_OK : ESP_FAIL);
    bool saved = hot_start && fixes && at("AT+CGNSSPWR=0,1", 10000, true);
    check("GNSS shutdown", saved || at("AT+CGNSSPWR=0", 5000, true) ? ESP_OK : ESP_FAIL);
}

void app_main(void)
{
    ESP_LOGI(TAG, "START T-Call A7670 V1.0 diagnostics");
    memory_test();
    ESP_ERROR_CHECK(gpio_set_direction(GPIO_NUM_12, GPIO_MODE_OUTPUT));
    for (unsigned i = 0; i < 6; ++i) {
        ESP_ERROR_CHECK(gpio_set_level(GPIO_NUM_12, !(i % 2)));
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    wifi_test();
    bluetooth_test();
    modem_test();
    check("heap integrity", heap_caps_check_integrity_all(true) ? ESP_OK : ESP_FAIL);
    ESP_LOGI(TAG, "COMPLETE failures=%u", failures);
}
