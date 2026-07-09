/*
 * Ambient environment monitor.
 *
 * Reads the upstream I2C BH1750 light sensors and BME280 temperature,
 * humidity, and pressure sensor.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#define ENVIRONMENT_BH1750_COUNT 2

typedef struct {
    bool online;
    uint8_t addr;
    float lux;
    esp_err_t error;
} environment_bh1750_sample_t;

typedef struct {
    environment_bh1750_sample_t bh1750[ENVIRONMENT_BH1750_COUNT];

    bool bme280_online;
    uint8_t bme280_addr;
    float temperature_c;
    float humidity_percent;
    float pressure_hpa;
    esp_err_t bme280_error;
} environment_sample_t;

esp_err_t environment_monitor_init(void);
esp_err_t environment_monitor_read(environment_sample_t *sample);
