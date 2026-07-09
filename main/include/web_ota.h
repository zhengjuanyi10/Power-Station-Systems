/*
 * Local browser-based OTA updater.
 *
 * Starts the local web monitor and HTTP upload page for build/power_station.bin.
 * The ESP32 creates its own SoftAP, so no external router is required.
 */

#pragma once

#include "esp_err.h"

esp_err_t web_ota_start(void);
