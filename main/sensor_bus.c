/*
 * Sensor bus bring-up.
 *
 * Uses the shared GPIO8/GPIO9 I2C bus owned by app_i2c_mux. Four INA226
 * modules are behind the TCA9548A mux; remaining I2C devices share the same
 * upstream bus.
 */

#include "sensor_bus.h"

#include "app_config.h"
#include "app_i2c_mux.h"

#include "esp_err.h"
#include "esp_log.h"

static const char *TAG = "sensor_bus";
static i2c_master_bus_handle_t s_main_i2c_bus;

esp_err_t sensor_bus_init(void)
{
    esp_err_t err = app_i2c_mux_init();
    if (err != ESP_OK) {
        return err;
    }

    s_main_i2c_bus = app_i2c_mux_bus();
    if (s_main_i2c_bus == NULL) {
        return ESP_ERR_INVALID_STATE;
    }

    ESP_LOGI(TAG, "I2C main bus shared: SDA=%d SCL=%d freq=%dHz",
             APP_I2C_MAIN_SDA_GPIO, APP_I2C_MAIN_SCL_GPIO, APP_I2C_FREQ_HZ);
    ESP_LOGI(TAG, "TCA9548 expected at 0x%02X; INA226 channels charger=%d solar=%d soil=%d module=%d",
             APP_TCA9548_ADDR,
             APP_TCA9548_INA226_CHARGER_CHANNEL,
             APP_TCA9548_INA226_SOLAR_CHANNEL,
             APP_TCA9548_INA226_SOIL_CHANNEL,
             APP_TCA9548_INA226_MODULE_CHANNEL);
    ESP_LOGI(TAG, "Planned upstream I2C devices: BME280 0x%02X/0x%02X, BH1750 0x%02X/0x%02X, DS3231 0x%02X",
             APP_BME280_ADDR_PRIMARY, APP_BME280_ADDR_SECONDARY,
             APP_BH1750_ADDR, APP_BH1750_ADDR_SECONDARY,
             APP_DS3231_ADDR);
    return ESP_OK;
}

static void scan_i2c_bus(const char *name, i2c_master_bus_handle_t bus)
{
    ESP_LOGI(TAG, "Scanning %s...", name);

    int found = 0;
    for (uint8_t address = 0x03; address <= 0x77; address++) {
        esp_err_t err = i2c_master_probe(bus, address, 50);
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "%s found device at 0x%02X", name, address);
            found++;
        }
    }

    if (found == 0) {
        ESP_LOGW(TAG, "%s found no I2C devices", name);
    } else {
        ESP_LOGI(TAG, "%s scan complete, found %d device(s)", name, found);
    }
}

void sensor_bus_scan_all(void)
{
    if (s_main_i2c_bus != NULL) {
        scan_i2c_bus("I2C main GPIO8/GPIO9 upstream bus", s_main_i2c_bus);
    }
}
