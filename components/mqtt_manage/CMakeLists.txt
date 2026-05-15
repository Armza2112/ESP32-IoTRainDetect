idf_component_register(
    SRCS "mqtt_manage.c"
    INCLUDE_DIRS "."
    REQUIRES
        nvs_flash
        esp_event
        json
        driver
        wifi_manager
        device_api
        mqtt
)
