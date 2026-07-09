/*
 * Shared GPIO8/GPIO9 I2C bus and TCA9548A mux helper.
 *
 * Keeps display touch and INA226 monitor from each creating their own I2C bus
 * or TCA device handle.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "driver/i2c_master.h"
#include "esp_err.h"

esp_err_t app_i2c_mux_init(void);
i2c_master_bus_handle_t app_i2c_mux_bus(void);
bool app_i2c_mux_bus_is_idle(void);
bool app_i2c_mux_tca_available(void);
esp_err_t app_i2c_mux_select(uint8_t channel);
esp_err_t app_i2c_mux_probe(uint8_t addr, int timeout_ms);
