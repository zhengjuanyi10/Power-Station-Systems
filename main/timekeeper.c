/*
 * DS3231 real-time clock helper.
 *
 * The RTC sits on the upstream GPIO8/GPIO9 I2C bus, not behind a TCA channel.
 */

#include "timekeeper.h"

#include "app_config.h"
#include "app_i2c_mux.h"

#include <stdbool.h>
#include <stdio.h>

#include "driver/i2c_master.h"
#include "esp_err.h"
#include "esp_log.h"

static const char *TAG = "timekeeper";

static i2c_master_dev_handle_t s_ds3231_dev;
static bool s_timekeeper_ready;

static uint8_t bcd_to_bin(uint8_t value)
{
    return (uint8_t)(((value >> 4) * 10) + (value & 0x0F));
}

esp_err_t timekeeper_init(void)
{
    if (s_timekeeper_ready) {
        return ESP_OK;
    }

    esp_err_t err = app_i2c_mux_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "DS3231 I2C bus init failed: %s", esp_err_to_name(err));
        return err;
    }
    if (!app_i2c_mux_bus_is_idle()) {
        return ESP_ERR_TIMEOUT;
    }

    err = app_i2c_mux_probe(APP_DS3231_ADDR, 50);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "DS3231 not found at 0x%02X", APP_DS3231_ADDR);
        return err;
    }

    i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = APP_DS3231_ADDR,
        .scl_speed_hz = APP_I2C_BRINGUP_FREQ_HZ,
    };
    err = i2c_master_bus_add_device(app_i2c_mux_bus(), &dev_config, &s_ds3231_dev);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "DS3231 add device failed: %s", esp_err_to_name(err));
        return err;
    }

    s_timekeeper_ready = true;
    ESP_LOGI(TAG, "DS3231 RTC ready at I2C address 0x%02X", APP_DS3231_ADDR);
    return ESP_OK;
}

esp_err_t timekeeper_get_time_string(char *buffer, size_t buffer_len)
{
    if (buffer == NULL || buffer_len == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    snprintf(buffer, buffer_len, "--:--:--");

    esp_err_t err = timekeeper_init();
    if (err != ESP_OK) {
        return err;
    }

    uint8_t reg = 0x00;
    uint8_t data[3] = {0};
    err = i2c_master_transmit_receive(s_ds3231_dev, &reg, 1, data, sizeof(data), 100);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "DS3231 time read failed: %s", esp_err_to_name(err));
        return err;
    }

    uint8_t sec = bcd_to_bin(data[0] & 0x7F);
    uint8_t min = bcd_to_bin(data[1] & 0x7F);
    uint8_t hour = bcd_to_bin(data[2] & 0x3F);
    snprintf(buffer, buffer_len, "%02u:%02u:%02u", hour, min, sec);
    return ESP_OK;
}
