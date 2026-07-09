/*
 * Initializes and reads the reserved DS3231 timekeeping layer.
 */

#pragma once

#include <stddef.h>

#include "esp_err.h"

esp_err_t timekeeper_init(void);
esp_err_t timekeeper_get_time_string(char *buffer, size_t buffer_len);