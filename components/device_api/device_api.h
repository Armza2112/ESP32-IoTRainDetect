#ifndef DEVICE_API_H
#define DEVICE_API_H

#include <stdbool.h>
#include "secrets.h"

#define DEVICE_MODEL        "208RainSensor"
#define DEVICE_MODEL_SERIAL "IoTRainSensorX2"

extern char device_id[64];

/* 6 relay channels: KC868-A6 PCF8574 P0-P5 */
extern bool status_relay[6];

/* float switch state: true = switch closed (water detected) */
extern bool input_float_switch;

extern bool check_reg_device;

void device_register(void);

#endif // DEVICE_API_H
