#include "storage.h"
#include "settings_report.h"
#include <string.h>
#include "nvs.h"
#include "esp_random.h"
#include "psa/crypto.h"

esp_err_t config_load(tracker_config_t *config)
{
    esp_err_t state_error=settings_report_config_load(config);
    if(state_error==ESP_OK)return tracker_config_valid(config)?ESP_OK:ESP_ERR_INVALID_STATE;
    if(state_error!=ESP_ERR_NVS_NOT_FOUND)return state_error;
    nvs_handle_t handle;
    esp_err_t err = nvs_open("tracker", NVS_READWRITE, &handle);
    if (err != ESP_OK) return err;
    memset(config, 0, sizeof(*config));
    size_t size = sizeof(*config);
    err = nvs_get_blob(handle, "config", config, &size);
    nvs_close(handle);
    if (err == ESP_ERR_NVS_NOT_FOUND) {
        tracker_defaults(config);
        esp_fill_random(config->salt, sizeof(config->salt));
        esp_fill_random(config->ble_key, sizeof(config->ble_key));
        return config_save(config) ? ESP_OK : ESP_FAIL;
    }
    if (err != ESP_OK) return err;
    size_t v1_size = (offsetof(tracker_config_t, apn_user) + 3) & ~(size_t)3;
    size_t v2_size = (offsetof(tracker_config_t, ble_key) + 3) & ~(size_t)3;
    if ((config->version == 1 && size == v1_size) || (config->version == 2 && size == v2_size)) {
        if (config->version == 1) {
            memset(config->apn_user, 0, sizeof(config->apn_user));
            memset(config->apn_pass, 0, sizeof(config->apn_pass));
        }
        config->version = TRACKER_VERSION;
        config->timing = (power_timing_t)POWER_TIMING_DEFAULTS;
        esp_fill_random(config->ble_key, sizeof(config->ble_key));
        if (!tracker_config_valid(config)) return ESP_ERR_INVALID_STATE;
        return config_save(config) ? ESP_OK : ESP_FAIL;
    }
    if (config->version == 3 && size == sizeof(tracker_config_v3_t)) {
        tracker_config_v3_t old;
        memcpy(&old, config, sizeof(old));
        tracker_config_upgrade(&old, config);
        if (!tracker_config_valid(config)) return ESP_ERR_INVALID_STATE;
        return config_save(config) ? ESP_OK : ESP_FAIL;
    }
    if (config->version == 4 && size == TRACKER_CONFIG_V4_SIZE) {
        tracker_config_upgrade_v4(config);
        if (!tracker_config_valid(config)) return ESP_ERR_INVALID_STATE;
        return config_save(config) ? ESP_OK : ESP_FAIL;
    }
    return size == sizeof(*config) && tracker_config_valid(config) ? ESP_OK : ESP_ERR_INVALID_STATE;
}

bool config_save(const tracker_config_t *config)
{ return settings_report_config_save(config); }

bool pin_hash(const uint8_t salt[16], const char *pin, uint8_t out[32])
{
    if (psa_crypto_init() != PSA_SUCCESS) return false;
    psa_key_derivation_operation_t op = PSA_KEY_DERIVATION_OPERATION_INIT;
    psa_status_t status = psa_key_derivation_setup(&op, PSA_ALG_PBKDF2_HMAC(PSA_ALG_SHA_256));
    if (status == PSA_SUCCESS) status = psa_key_derivation_input_integer(&op, PSA_KEY_DERIVATION_INPUT_COST, 10000);
    if (status == PSA_SUCCESS) status = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_SALT, salt, 16);
    if (status == PSA_SUCCESS) status = psa_key_derivation_input_bytes(&op, PSA_KEY_DERIVATION_INPUT_PASSWORD,
                                                                    (const uint8_t *)pin, strlen(pin));
    if (status == PSA_SUCCESS) status = psa_key_derivation_output_bytes(&op, out, 32);
    psa_key_derivation_abort(&op);
    return status == PSA_SUCCESS;
}

bool auth_mac(const uint8_t key[32], const char *text, uint8_t out[32])
{
    if (psa_crypto_init() != PSA_SUCCESS) return false;
    psa_key_attributes_t attrs = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attrs, PSA_KEY_TYPE_HMAC);
    psa_set_key_usage_flags(&attrs, PSA_KEY_USAGE_SIGN_MESSAGE);
    psa_set_key_algorithm(&attrs, PSA_ALG_HMAC(PSA_ALG_SHA_256));
    mbedtls_svc_key_id_t id;
    if (psa_import_key(&attrs, key, 32, &id) != PSA_SUCCESS) return false;
    size_t written;
    psa_status_t status = psa_mac_compute(id, PSA_ALG_HMAC(PSA_ALG_SHA_256),
                                        (const uint8_t *)text, strlen(text), out, 32, &written);
    psa_destroy_key(id);
    return status == PSA_SUCCESS && written == 32;
}
