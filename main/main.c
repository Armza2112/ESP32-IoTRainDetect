#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "esp_log.h"
#include "wifi_manager.h"
#include "device_api.h"
#include "mqtt_manage.h"

static const char *TAG = "MAIN";

static void startup_task(void *pvParameters)
{
    device_register();

    xTaskCreate(mqtt_task, "mqtt_task", 8192, NULL, 5, NULL);

    ESP_LOGI(TAG, "System ready. device_id = %s", device_id);
    vTaskDelete(NULL);
}

void app_main(void)
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_LOGW(TAG, "NVS partition issue — erasing and re-initializing");
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    wifi_init_sta();

    xTaskCreate(startup_task, "startup_task", 16384, NULL, 5, NULL);
}
