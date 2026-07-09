/*
 * Shared GPIO8/GPIO9 I2C bus and TCA9548A mux helper.
 */

#include "app_i2c_mux.h"

#include "app_config.h"

#include <stdbool.h>
#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "app_i2c_mux";

#define TCA_RETRY_PERIOD_MS 5000
#define I2C_STUCK_LOG_PERIOD_MS 2000

static i2c_master_bus_handle_t s_i2c_bus;
static i2c_master_dev_handle_t s_tca_dev;
static bool s_tca_available;
static uint8_t s_tca_addr = APP_TCA9548_ADDR;
static uint8_t s_selected_channel = 0xFF;
static TickType_t s_last_tca_probe_fail_tick;
static TickType_t s_last_stuck_log_tick;

static void app_i2c_mux_forget_tca(void)
{
    if (s_tca_dev != NULL) {
        esp_err_t err = i2c_master_bus_rm_device(s_tca_dev);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "remove stale TCA handle failed: %s", esp_err_to_name(err));
        }
        s_tca_dev = NULL;
    }
    s_tca_available = false;
    s_selected_channel = 0xFF;
}

static bool app_i2c_bus_lines_idle(bool log_when_stuck)
{
    int sda = gpio_get_level(APP_I2C_MAIN_SDA_GPIO);
    int scl = gpio_get_level(APP_I2C_MAIN_SCL_GPIO);
    bool idle = sda == 1 && scl == 1;

    if (!idle && log_when_stuck) {
        TickType_t now = xTaskGetTickCount();
        if (now - s_last_stuck_log_tick >= pdMS_TO_TICKS(I2C_STUCK_LOG_PERIOD_MS)) {
            s_last_stuck_log_tick = now;
            ESP_LOGW(TAG,
                     "I2C bus is not idle: SDA GPIO%d=%d SCL GPIO%d=%d. "
                     "Check 3V3 pull-ups, TCA VCC/GND, SDA/SCL wiring, and stuck devices.",
                     APP_I2C_MAIN_SDA_GPIO, sda, APP_I2C_MAIN_SCL_GPIO, scl);
        }
    }
    return idle;
}

static esp_err_t app_i2c_main_bus_init(void)
{
    if (s_i2c_bus != NULL) {
        return ESP_OK;
    }

    i2c_master_bus_config_t bus_config = {
        .i2c_port = APP_I2C_MAIN_PORT,
        .sda_io_num = APP_I2C_MAIN_SDA_GPIO,
        .scl_io_num = APP_I2C_MAIN_SCL_GPIO,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };

    esp_err_t err = i2c_new_master_bus(&bus_config, &s_i2c_bus);
    if (err == ESP_ERR_INVALID_STATE) {
        ESP_RETURN_ON_ERROR(i2c_master_get_bus_handle(APP_I2C_MAIN_PORT, &s_i2c_bus),
                            TAG, "get existing I2C bus failed");
        ESP_LOGW(TAG, "Using existing I2C bus on port %d", APP_I2C_MAIN_PORT);
        return ESP_OK;
    }
    ESP_RETURN_ON_ERROR(err, TAG, "I2C main bus init failed");

    ESP_LOGI(TAG, "I2C main bus ready: SDA=%d SCL=%d freq=%dHz",
             APP_I2C_MAIN_SDA_GPIO, APP_I2C_MAIN_SCL_GPIO, APP_I2C_BRINGUP_FREQ_HZ);
    return ESP_OK;
}

static esp_err_t app_i2c_mux_find_addr(uint8_t *addr_out)
{
    const int probe_timeout_ms = 35;

    if (!app_i2c_bus_lines_idle(true)) {
        return ESP_ERR_TIMEOUT;
    }

    if (i2c_master_probe(s_i2c_bus, APP_TCA9548_ADDR, probe_timeout_ms) == ESP_OK) {
        *addr_out = APP_TCA9548_ADDR;
        return ESP_OK;
    }

    esp_err_t reset_err = i2c_master_bus_reset(s_i2c_bus);
    if (reset_err != ESP_OK) {
        ESP_LOGW(TAG, "I2C bus reset after TCA probe miss failed: %s",
                 esp_err_to_name(reset_err));
    }
    return ESP_ERR_NOT_FOUND;
}

esp_err_t app_i2c_mux_init(void)
{
    ESP_RETURN_ON_ERROR(app_i2c_main_bus_init(), TAG, "I2C bus init failed");

    if (s_tca_dev != NULL) {
        return ESP_OK;
    }
    if (s_last_tca_probe_fail_tick != 0) {
        TickType_t now = xTaskGetTickCount();
        if (now - s_last_tca_probe_fail_tick < pdMS_TO_TICKS(TCA_RETRY_PERIOD_MS)) {
            return ESP_OK;
        }
    }

    uint8_t addr = APP_TCA9548_ADDR;
    esp_err_t err = app_i2c_mux_find_addr(&addr);
    if (err != ESP_OK) {
        s_tca_available = false;
        s_selected_channel = 0xFF;
        s_last_tca_probe_fail_tick = xTaskGetTickCount();
        ESP_LOGW(TAG, "TCA9548 not found at 0x%02X; downstream I2C devices stay offline: %s",
                 APP_TCA9548_ADDR, esp_err_to_name(err));
        return ESP_OK;
    }

    i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = APP_I2C_BRINGUP_FREQ_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(s_i2c_bus, &dev_config, &s_tca_dev),
                        TAG, "TCA9548 add device failed");

    s_tca_addr = addr;
    s_tca_available = true;
    s_selected_channel = 0xFF;
    s_last_tca_probe_fail_tick = 0;
    ESP_LOGI(TAG, "TCA9548 found at 0x%02X", s_tca_addr);
    return ESP_OK;
}

i2c_master_bus_handle_t app_i2c_mux_bus(void)
{
    return s_i2c_bus;
}

bool app_i2c_mux_bus_is_idle(void)
{
    return app_i2c_bus_lines_idle(false);
}

bool app_i2c_mux_tca_available(void)
{
    return s_tca_dev != NULL && s_tca_available;
}

esp_err_t app_i2c_mux_select(uint8_t channel)
{
    if (s_tca_dev == NULL || !s_tca_available) {
        return ESP_ERR_INVALID_STATE;
    }
    if (channel > 7) {
        return ESP_ERR_INVALID_ARG;
    }

    uint8_t mask = (uint8_t)(1U << channel);
    esp_err_t err = i2c_master_transmit(s_tca_dev, &mask, sizeof(mask), 100);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "select TCA 0x%02X channel %u failed: %s",
                 s_tca_addr, channel, esp_err_to_name(err));
        app_i2c_mux_forget_tca();
        if (s_i2c_bus != NULL) {
            esp_err_t reset_err = i2c_master_bus_reset(s_i2c_bus);
            if (reset_err != ESP_OK) {
                ESP_LOGW(TAG, "I2C bus reset after TCA select failed: %s",
                         esp_err_to_name(reset_err));
            }
        }
        return err;
    }
    s_selected_channel = channel;
    return ESP_OK;
}

esp_err_t app_i2c_mux_probe(uint8_t addr, int timeout_ms)
{
    if (s_i2c_bus == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!app_i2c_bus_lines_idle(true)) {
        return ESP_ERR_TIMEOUT;
    }
    return i2c_master_probe(s_i2c_bus, addr, timeout_ms);
}
