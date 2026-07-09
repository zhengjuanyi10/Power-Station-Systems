/*
 * INA226 monitor behind the TCA9548A I2C mux.
 *
 * The UI reads charger, PV, module-power, and reserved soil INA226 targets.
 * The sample structure keeps the selected mux channel visible for diagnostics.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    bool online;
    uint8_t addr;
    uint8_t tca_channel;
    float bus_voltage_v;
    float shunt_voltage_mv;
    float current_a;
    float power_w;
    esp_err_t last_error;
} ina226_sample_t;

typedef enum {
    INA226_TARGET_CHARGER = 0,
    INA226_TARGET_SOLAR,
    INA226_TARGET_MODULE,
    INA226_TARGET_SOIL,
    INA226_TARGET_OUTPUT,
} ina226_monitor_target_t;

esp_err_t ina226_monitor_init(void);
esp_err_t ina226_monitor_read(ina226_sample_t *sample);
esp_err_t ina226_monitor_read_target(ina226_monitor_target_t target,
                                     ina226_sample_t *sample);
