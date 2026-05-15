#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "freertos/queue.h"
#include "mqtt_client.h"
#include "cJSON.h"
#include "esp_log.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "wifi_manager.h"
#include "device_api.h"
#include "mqtt_manage.h"

static const char *TAG = "MQTT";

/* Float switch — IO-1, external 4.7K pull-up, connect between IO-1 and GND */
#define FLOAT_SWITCH_GPIO  32

/* PCF8574 I2C — SDA=GPIO4, SCL=GPIO15 (KC868-A6 schematic U22 pin26/pin23) */
#define I2C_MASTER_SCL_IO    15
#define I2C_MASTER_SDA_IO    4
#define I2C_MASTER_PORT      I2C_NUM_0
#define I2C_MASTER_FREQ_HZ   100000
#define I2C_TIMEOUT_MS       50

#define PCF8574_RELAY_ADDR   0x24
#define RELAY_COUNT          6

static uint8_t relay_byte     = 0xFF;  /* 0xFF = all OFF (active LOW) */
static bool    relay_i2c_ok   = false;

static i2c_master_bus_handle_t i2c_bus_handle    = NULL;
static i2c_master_dev_handle_t pcf8574_dev_handle = NULL;

bool mqtt_connected = false;
static esp_mqtt_client_handle_t mqtt_client = NULL;

static QueueHandle_t gpio_event_queue = NULL;

/* ============================================================
 *  I2C init
 * ============================================================ */
static void i2c_master_init(void)
{
    gpio_set_direction(I2C_MASTER_SDA_IO, GPIO_MODE_INPUT);
    gpio_set_direction(I2C_MASTER_SCL_IO, GPIO_MODE_INPUT);
    ESP_LOGI(TAG, "Pre-init SDA(GPIO%d)=%d  SCL(GPIO%d)=%d",
             I2C_MASTER_SDA_IO, gpio_get_level(I2C_MASTER_SDA_IO),
             I2C_MASTER_SCL_IO, gpio_get_level(I2C_MASTER_SCL_IO));

    i2c_master_bus_config_t bus_cfg = {
        .clk_source        = I2C_CLK_SRC_DEFAULT,
        .i2c_port          = I2C_MASTER_PORT,
        .sda_io_num        = I2C_MASTER_SDA_IO,
        .scl_io_num        = I2C_MASTER_SCL_IO,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &i2c_bus_handle);
    ESP_LOGI(TAG, "i2c_new_master_bus: %s (SDA=%d SCL=%d)",
             esp_err_to_name(ret), I2C_MASTER_SDA_IO, I2C_MASTER_SCL_IO);
    if (ret != ESP_OK) return;

    ESP_LOGI(TAG, "[I2C_SCAN] scanning 0x08-0x77...");
    for (uint8_t addr = 0x08; addr <= 0x77; addr++)
    {
        if (i2c_master_probe(i2c_bus_handle, addr, I2C_TIMEOUT_MS) == ESP_OK)
            ESP_LOGI(TAG, "[I2C_SCAN] found device @ 0x%02X", addr);
    }
    ESP_LOGI(TAG, "[I2C_SCAN] done");

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address  = PCF8574_RELAY_ADDR,
        .scl_speed_hz    = I2C_MASTER_FREQ_HZ,
    };
    ret = i2c_master_bus_add_device(i2c_bus_handle, &dev_cfg, &pcf8574_dev_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2c_master_bus_add_device failed: %s", esp_err_to_name(ret));
        return;
    }

    ret = i2c_master_transmit(pcf8574_dev_handle, &relay_byte, 1, I2C_TIMEOUT_MS);
    relay_i2c_ok = (ret == ESP_OK);
    ESP_LOGI(TAG, "Relay PCF8574 @ 0x%02X : %s",
             PCF8574_RELAY_ADDR, relay_i2c_ok ? "OK" : esp_err_to_name(ret));
}

/* ============================================================
 *  PCF8574 relay write
 * ============================================================ */
static esp_err_t pcf8574_relay_write(uint8_t data)
{
    if (!pcf8574_dev_handle) return ESP_FAIL;
    return i2c_master_transmit(pcf8574_dev_handle, &data, 1, I2C_TIMEOUT_MS);
}

/* ============================================================
 *  Set relay (PCF8574 active LOW)
 * ============================================================ */
static void relay_set(int channel, bool value)
{
    if (channel < 0 || channel >= RELAY_COUNT)
    {
        ESP_LOGE(TAG, "Invalid relay channel: %d", channel);
        return;
    }

    if (value)
        relay_byte &= ~(1 << channel);
    else
        relay_byte |=  (1 << channel);

    status_relay[channel] = value;

    if (relay_i2c_ok)
    {
        esp_err_t ret = pcf8574_relay_write(relay_byte);
        ESP_LOGI(TAG, "Relay CH%d = %s [byte=0x%02X] %s",
                 channel, value ? "ON" : "OFF", relay_byte,
                 ret == ESP_OK ? "" : esp_err_to_name(ret));
    }
    else
    {
        ESP_LOGW(TAG, "Relay CH%d = %s (PCF8574 not ready)", channel, value ? "ON" : "OFF");
    }
}

/* ============================================================
 *  Float switch GPIO ISR
 * ============================================================ */
static void IRAM_ATTR float_switch_isr_handler(void *arg)
{
    uint32_t gpio_num = (uint32_t)arg;
    xQueueSendFromISR(gpio_event_queue, &gpio_num, NULL);
}

static void float_switch_gpio_init(void)
{
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << FLOAT_SWITCH_GPIO),
        .mode         = GPIO_MODE_INPUT,
        .pull_up_en   = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_ANYEDGE,
    };
    gpio_config(&io_conf);

    gpio_install_isr_service(0);
    gpio_isr_handler_add(FLOAT_SWITCH_GPIO, float_switch_isr_handler,
                         (void *)FLOAT_SWITCH_GPIO);

    input_float_switch = (gpio_get_level(FLOAT_SWITCH_GPIO) == 0);

    ESP_LOGI(TAG, "Float switch GPIO%d initialized. Initial=%s",
             FLOAT_SWITCH_GPIO, input_float_switch ? "CLOSED" : "OPEN");
}

/* ============================================================
 *  Publish relay status
 * ============================================================ */
void mqtt_publish_relay_status(void)
{
    if (!mqtt_connected || strlen(device_id) == 0) return;

    char topic[128];
    snprintf(topic, sizeof(topic), "iot208/%s/relay/status", device_id);

    cJSON *root = cJSON_CreateObject();
    cJSON *arr  = cJSON_CreateArray();
    for (int i = 0; i < RELAY_COUNT; i++)
        cJSON_AddItemToArray(arr, cJSON_CreateBool(status_relay[i]));
    cJSON_AddItemToObject(root, "relay", arr);
    cJSON_AddBoolToObject(root, "is_active", true);

    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    esp_mqtt_client_publish(mqtt_client, topic, payload, 0, 1, 0);
    ESP_LOGI(TAG, "Published -> %s : %s", topic, payload);
    free(payload);
}

/* ============================================================
 *  Publish float switch input status
 * ============================================================ */
void mqtt_publish_input_status(void)
{
    if (!mqtt_connected || strlen(device_id) == 0) return;

    char topic[128];
    snprintf(topic, sizeof(topic), "iot208/%s/input/status", device_id);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "input",     input_float_switch);
    cJSON_AddBoolToObject(root, "is_active", true);

    char *payload = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);

    esp_mqtt_client_publish(mqtt_client, topic, payload, 0, 1, 0);
    ESP_LOGI(TAG, "Published -> %s : %s", topic, payload);
    free(payload);
}

/* ============================================================
 *  Float switch task — 10s debounce then publish
 * ============================================================ */
static void float_switch_task(void *pvParameters)
{
    uint32_t gpio_num;
    for (;;)
    {
        if (xQueueReceive(gpio_event_queue, &gpio_num, portMAX_DELAY) == pdTRUE)
        {
            ESP_LOGI(TAG, "Float switch changed, waiting 10s to confirm...");

            vTaskDelay(pdMS_TO_TICKS(10000));

            bool current_state = (gpio_get_level(FLOAT_SWITCH_GPIO) == 0);

            if (current_state != input_float_switch)
            {
                input_float_switch = current_state;
                ESP_LOGI(TAG, "State stable for 10s -> %s",
                         input_float_switch ? "CLOSED (water detected)" : "OPEN");
                mqtt_publish_input_status();
            }
            else
            {
                ESP_LOGI(TAG, "State reverted within 10s, ignored.");
            }

            while (xQueueReceive(gpio_event_queue, &gpio_num, 0) == pdTRUE) {}
        }
    }
}

/* ============================================================
 *  Handle relay command
 * ============================================================ */
static void handle_relay_cmd(const char *payload_str)
{
    cJSON *root = cJSON_Parse(payload_str);
    if (!root) { ESP_LOGE(TAG, "Invalid JSON"); return; }

    cJSON *ch  = cJSON_GetObjectItem(root, "channel");
    cJSON *val = cJSON_GetObjectItem(root, "value");

    if (!cJSON_IsNumber(ch) || !cJSON_IsBool(val))
    {
        ESP_LOGE(TAG, "Missing channel/value");
        cJSON_Delete(root);
        return;
    }

    relay_set(ch->valueint, cJSON_IsTrue(val));
    mqtt_publish_relay_status();
    cJSON_Delete(root);
}

/* ============================================================
 *  MQTT Event Handler
 * ============================================================ */
static void mqtt_event_handler(void *args, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    esp_mqtt_event_handle_t event = event_data;
    switch (event_id)
    {
    case MQTT_EVENT_CONNECTED:
        ESP_LOGI(TAG, "MQTT Connected");
        mqtt_connected = true;
        if (strlen(device_id) > 0)
        {
            char topic_cmd[128];
            snprintf(topic_cmd, sizeof(topic_cmd), "iot208/%s/relay/cmd", device_id);
            esp_mqtt_client_subscribe(event->client, topic_cmd, 1);
            ESP_LOGI(TAG, "Subscribed: %s", topic_cmd);
        }
        mqtt_publish_relay_status();
        mqtt_publish_input_status();
        break;
    case MQTT_EVENT_DISCONNECTED:
        ESP_LOGW(TAG, "MQTT Disconnected");
        mqtt_connected = false;
        break;
    case MQTT_EVENT_DATA:
    {
        char *topic   = strndup(event->topic, event->topic_len);
        char *payload = strndup(event->data,  event->data_len);
        if (!topic || !payload) { free(topic); free(payload); break; }
        ESP_LOGI(TAG, "TOPIC=%s DATA=%s", topic, payload);
        char topic_cmd[128];
        snprintf(topic_cmd, sizeof(topic_cmd), "iot208/%s/relay/cmd", device_id);
        if (strcmp(topic, topic_cmd) == 0) handle_relay_cmd(payload);
        free(topic); free(payload);
        break;
    }
    case MQTT_EVENT_ERROR:
        ESP_LOGE(TAG, "MQTT Error");
        break;
    default: break;
    }
}

/* ============================================================
 *  MQTT Task
 * ============================================================ */
void mqtt_task(void *pvParameters)
{
    i2c_master_init();

    gpio_event_queue = xQueueCreate(10, sizeof(uint32_t));
    float_switch_gpio_init();
    xTaskCreate(float_switch_task, "float_sw_task", 4096, NULL, 4, NULL);

    while (!check_reg_device)
    {
        ESP_LOGW(TAG, "Waiting for device registration...");
        vTaskDelay(pdMS_TO_TICKS(500));
    }

    if (strlen(device_id) == 0)
    {
        ESP_LOGE(TAG, "No device_id");
        vTaskDelete(NULL);
        return;
    }

    xEventGroupWaitBits(wifi_event_group, WIFI_CONNECTED_BIT,
                        pdFALSE, pdTRUE, portMAX_DELAY);

    static char lwt_topic[128];
    snprintf(lwt_topic, sizeof(lwt_topic), "iot208/%s/relay/status", device_id);
    const char *lwt_msg = "{\"relay\":[false,false,false,false,false,false],\"is_active\":false}";

    esp_mqtt_client_config_t mqtt_cfg = {
        .broker.address.uri             = MQTT_BROKER_URI,
        .session.keepalive              = 60,
        .network.disable_auto_reconnect = false,
        .network.timeout_ms             = 15000,
        .network.reconnect_timeout_ms   = 5000,
        .buffer.size                    = 1024,
        .buffer.out_size                = 1024,
        .outbox.limit                   = 4096,
        .session.last_will.topic        = lwt_topic,
        .session.last_will.msg          = lwt_msg,
        .session.last_will.msg_len      = strlen(lwt_msg),
        .session.last_will.qos          = 1,
        .session.last_will.retain       = false,
    };

    mqtt_client = esp_mqtt_client_init(&mqtt_cfg);
    esp_mqtt_client_register_event(mqtt_client, ESP_EVENT_ANY_ID,
                                   mqtt_event_handler, NULL);
    esp_mqtt_client_start(mqtt_client);

    ESP_LOGI(TAG, "MQTT started -> %s", MQTT_BROKER_URI);
    vTaskDelete(NULL);
}
