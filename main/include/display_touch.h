/*
 * Capacitive touch helpers for the local ILI9488 screen.
 *
 * The touch controller is connected through TCA9548A channel 7 on the shared
 * GPIO8/GPIO9 I2C bus. The driver auto-detects common controllers first so
 * hardware bring-up can continue before the exact panel chip is confirmed.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

typedef struct {
    bool online;
    bool pressed;
    int irq_level;
    uint16_t raw_x;
    uint16_t raw_y;
    uint16_t pressure;
    uint8_t i2c_addr;
    uint8_t x_rx[3];
    uint8_t y_rx[3];
    esp_err_t last_error;
} touch_sample_t;

void display_touch_boot_probe(void);
void display_touch_calibration_run(void);
void display_touch_log_sample(const touch_sample_t *sample);

esp_err_t display_touch_read_sample(touch_sample_t *sample);
esp_err_t display_touch_scan_channel(uint8_t *first_addr, size_t *found_count);
bool display_touch_raw_pair_usable(uint16_t raw_x, uint16_t raw_y);
bool display_touch_raw_values_to_screen(uint16_t raw_x, uint16_t raw_y,
                                        int *screen_x, int *screen_y);
