/*
 * Initializes planned sensor communication buses.
 */

#pragma once

#include "esp_err.h"

esp_err_t sensor_bus_init(void);
void sensor_bus_scan_all(void);
