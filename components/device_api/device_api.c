#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_http_client.h"
#include "esp_mac.h"
#include "esp_log.h"
#include "cJSON.h"
#include "nvs_flash.h"
#include "nvs.h"
#include "esp_crt_bundle.h"
#include "device_api.h"

static const char *TAG = "DEVICE_API";

char device_id[64]      = "";
bool status_relay[6]    = {false, false, false, false, false, false};
bool input_float_switch = false;
bool check_reg_device   = false;

static void save_device_id_nvs(const char *id)
{
    nvs_handle_t handle;
    if (nvs_open("device", NVS_READWRITE, &handle) != ESP_OK)
    {
        ESP_LOGE(TAG, "Failed to open NVS namespace 'device'");
        return;
    }
    nvs_set_str(handle, "device_id", id);
    nvs_commit(handle);
    nvs_close(handle);
    ESP_LOGI(TAG, "device_id saved to NVS: %s", id);
}

static bool load_device_id_nvs(void)
{
    nvs_handle_t handle;
    if (nvs_open("device", NVS_READONLY, &handle) != ESP_OK)
        return false;

    size_t len = sizeof(device_id);
    esp_err_t err = nvs_get_str(handle, "device_id", device_id, &len);
    nvs_close(handle);

    if (err == ESP_OK && strlen(device_id) > 0)
    {
        ESP_LOGI(TAG, "device_id loaded from NVS: %s", device_id);
        return true;
    }
    return false;
}

void device_register(void)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "mac_address",  mac_str);
    cJSON_AddStringToObject(root, "model",        DEVICE_MODEL);
    cJSON_AddStringToObject(root, "model_serial", DEVICE_MODEL_SERIAL);

    /* Server validation requires exactly 4 elements */
    cJSON *relay_arr = cJSON_CreateArray();
    for (int i = 0; i < 4; i++)
        cJSON_AddItemToArray(relay_arr, cJSON_CreateBool(false));
    cJSON_AddItemToObject(root, "status_relay", relay_arr);

    char *post_data = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    char reg_url[128];
    snprintf(reg_url, sizeof(reg_url), "%s/devices/register", API_BASE_URL);

    esp_http_client_config_t config = {
        .url                = reg_url,
        .method             = HTTP_METHOD_POST,
        .timeout_ms         = 10000,
        .crt_bundle_attach  = esp_crt_bundle_attach,
    };

    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_http_client_set_header(client, "Content-Type", "application/json");

    ESP_LOGI(TAG, "POST %s", reg_url);
    ESP_LOGI(TAG, "Body: %s", post_data);

    esp_err_t err = esp_http_client_open(client, strlen(post_data));
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "HTTP open failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(client);
        free(post_data);
        load_device_id_nvs();
        check_reg_device = true;
        return;
    }

    esp_http_client_write(client, post_data, strlen(post_data));
    free(post_data);

    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    ESP_LOGI(TAG, "HTTP Status = %d", status);

    char buffer[1024];
    int read_len = esp_http_client_read_response(client, buffer, sizeof(buffer) - 1);
    esp_http_client_cleanup(client);

    if (read_len > 0)
    {
        buffer[read_len] = '\0';
        ESP_LOGI(TAG, "Response: %s", buffer);

        cJSON *resp = cJSON_Parse(buffer);
        if (resp)
        {
            cJSON *data = cJSON_GetObjectItem(resp, "data");
            if (data && !cJSON_IsNull(data))
            {
                cJSON *did = cJSON_GetObjectItem(data, "device_id");
                if (did && cJSON_IsString(did))
                {
                    strncpy(device_id, did->valuestring, sizeof(device_id) - 1);
                    device_id[sizeof(device_id) - 1] = '\0';
                    save_device_id_nvs(device_id);
                    ESP_LOGI(TAG, "Registered! device_id = %s", device_id);
                }
                else
                {
                    ESP_LOGW(TAG, "device_id not found in response data");
                    load_device_id_nvs();
                }
            }
            else
            {
                ESP_LOGI(TAG, "Device already registered, loading device_id from NVS");
                load_device_id_nvs();
            }
            cJSON_Delete(resp);
        }
        else
        {
            ESP_LOGE(TAG, "JSON parse failed, loading device_id from NVS");
            load_device_id_nvs();
        }
    }
    else
    {
        ESP_LOGW(TAG, "Empty response, loading device_id from NVS");
        load_device_id_nvs();
    }

    check_reg_device = true;
    ESP_LOGI(TAG, "Registration done. device_id = \"%s\"", device_id);
}
