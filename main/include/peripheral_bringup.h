/*
 * One-shot bring-up helpers for peripheral modules without telemetry buses.
 *
 * Tests the MAX98357 I2S output path and centers the two tracker servos.
 */

#pragma once

#include "esp_err.h"

esp_err_t peripheral_bringup_start(void);
