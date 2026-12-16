#include "status_led.h"
#include "storage.h"
#include "flash_ring.h"
#include "esp_partition.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <inttypes.h>
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_mac.h"
#include "esp_vfs_fat.h"
#include "driver/sdspi_host.h"
#include "driver/spi_common.h"

static FILE *journal;
static flash_ring_t ring;
static bool flash_active;

static bool flash_read(void *ctx, size_t off, void *data, size_t size)
{ return esp_partition_read(ctx,off,data,size)==ESP_OK; }
static bool flash_write(void *ctx, size_t off, const void *data, size_t size)
{ return esp_partition_write(ctx,off,data,size)==ESP_OK; }
static bool flash_erase(void *ctx, size_t off, size_t size)
{ return esp_partition_erase_range(ctx,off,size)==ESP_OK; }
static bool use_flash(void)
{
    if(flash_active) return ring.ready;
    const esp_partition_t *part=esp_partition_find_first(ESP_PARTITION_TYPE_DATA,0x40,"telemetry");
    if(!part || part->encrypted) return false;
    flash_active=flash_ring_open(&ring,(ring_io_t){(void *)part,part->size,flash_read,flash_write,flash_erase});
    if(flash_active) ESP_LOGW("storage","Using circular Flash journal; oldest records replaced when full");
    return flash_active;
}
const char *journal_backend(void)
{ return journal ? "sd" : flash_active && ring.ready ? "flash" : "none"; }
static uint64_t sequence;
static uint32_t boot_id[4];
static char device_id[13];

#ifndef TRACKER_TCALL
static esp_err_t mount_sd(void)
{
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    spi_bus_config_t bus = {
        .mosi_io_num = 15, .miso_io_num = 2, .sclk_io_num = 14,
        .quadwp_io_num = -1, .quadhd_io_num = -1, .max_transfer_sz = 4096,
    };
    esp_err_t err = spi_bus_initialize(host.slot, &bus, SDSPI_DEFAULT_DMA);
    if (err != ESP_OK) return err;
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = 13;
    slot.host_id = host.slot;
    esp_vfs_fat_sdmmc_mount_config_t mount = {.format_if_mount_failed = false, .max_files = 4};
    sdmmc_card_t *card;
    err = esp_vfs_fat_sdspi_mount("/sd", &host, &slot, &mount, &card);
    if (err != ESP_OK) { spi_bus_free(host.slot); return err; }
    char path[96];
    snprintf(path, sizeof(path), "/sd/track-%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32 ".jsonl",
             boot_id[0], boot_id[1], boot_id[2], boot_id[3]);
    journal = fopen(path, "wx");
    return journal ? ESP_OK : ESP_FAIL;
}

#endif
esp_err_t journal_mount(void)
{
    esp_fill_random(boot_id, sizeof(boot_id));
    uint8_t mac[6];
    esp_err_t err = esp_read_mac(mac, ESP_MAC_WIFI_STA);
    if (err != ESP_OK) return err;
    snprintf(device_id, sizeof(device_id), "%02x%02x%02x%02x%02x%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
#ifndef TRACKER_TCALL
    esp_err_t sd_error=mount_sd();
    if(sd_error==ESP_OK) return ESP_OK;
    ESP_LOGW("storage","SD unavailable (%s)",esp_err_to_name(sd_error));
#endif
    return use_flash() ? ESP_OK : ESP_FAIL;
}

static bool append_record(const char *source, const char *type, const char *utc, const char *data_json)
{
    char record[RING_PAYLOAD_SIZE+1];
    int n = snprintf(record,sizeof(record),
        "{\"v\":1,\"device\":\"%s\",\"boot\":\"%08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32
        "\",\"seq\":%" PRIu64 ",\"uptime_ms\":%" PRIi64 ",\"utc\":%s%s%s,\"source\":\"%s\",\"type\":\"%s\",\"data\":%s}\n",
        device_id, boot_id[0], boot_id[1], boot_id[2], boot_id[3], sequence++, esp_timer_get_time()/1000,
        utc ? "\"" : "", utc ? utc : "null", utc ? "\"" : "", source, type, data_json);
    if(n<=0 || (size_t)n>=sizeof(record)) return false;
    if(journal) {
        if(fwrite(record,1,n,journal)==(size_t)n && fflush(journal)==0 && fsync(fileno(journal))==0) return true;
        fclose(journal);journal=NULL;
        ESP_LOGW("storage","SD write failed; switching to Flash");
    }
    return use_flash() && flash_ring_append(&ring,record,n);
}


bool journal_append(const char *source, const char *type, const char *utc, const char *data_json)
{
    bool ok=append_record(source,type,utc,data_json);
    status_led_set(STATUS_LED_STORAGE_ERROR,!ok);
    return ok;
}

void journal_close(void)
{
    if(journal){fflush(journal);fsync(fileno(journal));fclose(journal);journal=NULL;}
}

bool journal_flash_after(uint64_t after,ring_position_fn visit,void *context)
{ return use_flash() && flash_ring_visit_after(&ring,after,visit,context); }
