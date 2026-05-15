#ifndef MQTT_MANAGE_H
#define MQTT_MANAGE_H

#include <stdbool.h>

extern bool mqtt_connected;

void mqtt_task(void *pvParameters);

void mqtt_publish_relay_status(void);
void mqtt_publish_input_status(void);

#endif // MQTT_MANAGE_H
