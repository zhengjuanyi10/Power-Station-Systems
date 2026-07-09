/*
 * ILI9488 raw SPI drawing helpers.
 *
 * Owns the LCD SPI device, the shared SPI bus setup, and the small built-in
 * ASCII text renderer used by the bring-up UI.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

esp_err_t lcd_init(void);
void lcd_set_backlight(bool on);

esp_err_t lcd_fill_rect(int x, int y, int width, int height,
                        uint8_t r, uint8_t g, uint8_t b);
esp_err_t lcd_fill_screen(uint8_t r, uint8_t g, uint8_t b);
esp_err_t lcd_draw_box(int x, int y, int width, int height,
                       uint8_t r, uint8_t g, uint8_t b);

void lcd_draw_text_at(int x, int y, const char *text, int scale,
                      uint8_t r, uint8_t g, uint8_t b);
void lcd_draw_text_centered(int x, int y, int width, const char *text,
                            int scale, uint8_t r, uint8_t g, uint8_t b);
