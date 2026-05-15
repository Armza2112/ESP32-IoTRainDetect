#ifndef WIFI_MANAGER_H
#define WIFI_MANAGER_H

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "secrets.h"

#define WIFI_CONNECTED_BIT    BIT0
#define WIFI_DISCONNECTED_BIT BIT1

extern EventGroupHandle_t wifi_event_group;

void wifi_init_sta(void);

#endif // WIFI_MANAGER_H
