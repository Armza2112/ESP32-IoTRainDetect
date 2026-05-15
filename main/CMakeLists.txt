idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS ""
    REQUIRES
        nvs_flash
        secrets
        wifi_manager
        device_api
        mqtt_manage
)
