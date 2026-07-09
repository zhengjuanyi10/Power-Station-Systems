/*
 * INA226 monitor implementation.
 *
 * Four INA226 modules sit behind the shared TCA9548A mux. The UI can read a
 * selected target: charger input, PV input, board/module output, reserved soil
 * input, or temporary external-output DC monitor.
 */

#include "ina226_monitor.h"

#include "app_config.h"
#include "app_i2c_mux.h"
#include "app_log.h"

#include <string.h>

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"

static const char *TAG = "ina226_monitor";

#define INA226_REG_SHUNT_VOLTAGE 0x01
#define INA226_REG_BUS_VOLTAGE 0x02

typedef struct {
    ina226_monitor_target_t target;
    const char *name;
    uint8_t channel;
    uint8_t preferred_addr;
} ina226_target_config_t;

static i2c_master_dev_handle_t s_ina_dev;
static uint8_t s_ina_addr;
static bool s_paths_logged;

static const ina226_target_config_t s_targets[] = {
    {INA226_TARGET_CHARGER, "charger", APP_TCA9548_INA226_CHARGER_CHANNEL, APP_INA226_CHARGER_ADDR},
    {INA226_TARGET_SOLAR, "solar", APP_TCA9548_INA226_SOLAR_CHANNEL, APP_INA226_SOLAR_ADDR},
    {INA226_TARGET_MODULE, "module", APP_TCA9548_INA226_MODULE_CHANNEL, APP_INA226_MODULE_ADDR},
    {INA226_TARGET_SOIL, "soil", APP_TCA9548_INA226_SOIL_CHANNEL, APP_INA226_SOIL_ADDR},
    {INA226_TARGET_OUTPUT, "output", APP_TCA9548_INA226_OUTPUT_CHANNEL, APP_INA226_OUTPUT_ADDR},
};

static const ina226_target_config_t *ina226_target_config(ina226_monitor_target_t target)
{
    for (size_t i = 0; i < sizeof(s_targets) / sizeof(s_targets[0]); i++) {
        if (s_targets[i].target == target) {
            return &s_targets[i];
        }
    }
    return &s_targets[0];
}

static void ina226_log_path(const char *label, uint8_t channel, uint8_t addr)
{
    ESP_LOGI(TAG, "INA226 %s path: TCA CH%u SD%u/SC%u addr=0x%02X",
             label, channel, channel, channel, addr);
}

esp_err_t ina226_monitor_init(void)
{
    ESP_RETURN_ON_ERROR(app_i2c_mux_init(), TAG, "I2C/TCA init failed");
    if (!s_paths_logged) {
        ina226_log_path("charger", APP_TCA9548_INA226_CHARGER_CHANNEL, APP_INA226_CHARGER_ADDR);
        ina226_log_path("solar", APP_TCA9548_INA226_SOLAR_CHANNEL, APP_INA226_SOLAR_ADDR);
        ina226_log_path("module", APP_TCA9548_INA226_MODULE_CHANNEL, APP_INA226_MODULE_ADDR);
        ina226_log_path("soil reserved", APP_TCA9548_INA226_SOIL_CHANNEL, APP_INA226_SOIL_ADDR);
        ina226_log_path("output dc", APP_TCA9548_INA226_OUTPUT_CHANNEL, APP_INA226_OUTPUT_ADDR);
        s_paths_logged = true;
    }
    if (!app_i2c_mux_tca_available()) {
        return ESP_ERR_INVALID_STATE;
    }
    return ESP_OK;
}

static esp_err_t ina226_attach_device(uint8_t addr)
{
    if (s_ina_dev != NULL && s_ina_addr == addr) {
        return ESP_OK;
    }
    if (s_ina_dev != NULL) {
        APP_LOG_ON_ERROR(i2c_master_bus_rm_device(s_ina_dev));
        s_ina_dev = NULL;
    }

    i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = APP_I2C_BRINGUP_FREQ_HZ,
    };

    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(app_i2c_mux_bus(), &dev_config, &s_ina_dev),
                        TAG, "INA226 add device 0x%02X failed", addr);
    s_ina_addr = addr;
    return ESP_OK;
}

static esp_err_t ina226_detect_target(const ina226_target_config_t *cfg, ina226_sample_t *sample)
{
    sample->tca_channel = cfg->channel;
    sample->addr = cfg->preferred_addr;

    ESP_RETURN_ON_ERROR(app_i2c_mux_select(cfg->channel), TAG,
                        "select %s INA226 channel failed", cfg->name);

    if (app_i2c_mux_probe(cfg->preferred_addr, 50) == ESP_OK) {
        ESP_LOGI(TAG, "%s INA226 found at 0x%02X via TCA CH%u SD%u/SC%u",
                 cfg->name, cfg->preferred_addr, cfg->channel, cfg->channel, cfg->channel);
        sample->addr = cfg->preferred_addr;
        return ina226_attach_device(cfg->preferred_addr);
    }

    for (uint8_t addr = 0x40; addr <= 0x4F; addr++) {
        if (addr == cfg->preferred_addr) {
            continue;
        }
        if (app_i2c_mux_probe(addr, 50) == ESP_OK) {
            ESP_LOGI(TAG, "%s INA226 found by scan at 0x%02X via TCA CH%u SD%u/SC%u",
                     cfg->name, addr, cfg->channel, cfg->channel, cfg->channel);
            sample->addr = addr;
            return ina226_attach_device(addr);
        }
    }

    ESP_LOGW(TAG, "No %s INA226 found on TCA CH%u SD%u/SC%u, tried 0x40-0x4F",
             cfg->name, cfg->channel, cfg->channel, cfg->channel);
    return ESP_ERR_NOT_FOUND;
}

static esp_err_t ina226_read_word(uint8_t reg, uint16_t *value)
{
    uint8_t rx[2] = {0};
    ESP_RETURN_ON_ERROR(i2c_master_transmit_receive(s_ina_dev, &reg, 1, rx, sizeof(rx), 100),
                        TAG, "INA226 read reg 0x%02X failed", reg);
    *value = ((uint16_t)rx[0] << 8) | rx[1];
    return ESP_OK;
}

esp_err_t ina226_monitor_read_target(ina226_monitor_target_t target, ina226_sample_t *sample)
{
    memset(sample, 0, sizeof(*sample));

    const ina226_target_config_t *cfg = ina226_target_config(target);
    sample->addr = cfg->preferred_addr;
    sample->tca_channel = cfg->channel;

    esp_err_t err = ina226_monitor_init();
    if (err != ESP_OK) {
        sample->last_error = err;
        return err;
    }

    if (s_ina_dev == NULL || s_ina_addr != cfg->preferred_addr) {
        err = ina226_detect_target(cfg, sample);
        if (err != ESP_OK) {
            sample->last_error = err;
            return err;
        }
    }

    err = app_i2c_mux_select(cfg->channel);
    if (err != ESP_OK) {
        sample->last_error = err;
        return err;
    }

    uint16_t bus_raw = 0;
    uint16_t shunt_raw_u = 0;
    err = ina226_read_word(INA226_REG_BUS_VOLTAGE, &bus_raw);
    if (err == ESP_OK) {
        err = ina226_read_word(INA226_REG_SHUNT_VOLTAGE, &shunt_raw_u);
    }
    if (err != ESP_OK) {
        sample->last_error = err;
        sample->online = false;
        if (s_ina_dev != NULL) {
            APP_LOG_ON_ERROR(i2c_master_bus_rm_device(s_ina_dev));
            s_ina_dev = NULL;
        }
        return err;
    }

    int16_t shunt_raw = (int16_t)shunt_raw_u;
    float shunt_v = shunt_raw * 0.0000025f;
    sample->addr = s_ina_addr;
    sample->tca_channel = cfg->channel;
    sample->bus_voltage_v = bus_raw * 0.00125f;
    sample->shunt_voltage_mv = shunt_v * 1000.0f;
    sample->current_a = shunt_v / APP_INA226_CHARGER_SHUNT_OHMS;
    sample->power_w = sample->bus_voltage_v * sample->current_a;
    sample->online = true;
    sample->last_error = ESP_OK;
    return ESP_OK;
}

esp_err_t ina226_monitor_read(ina226_sample_t *sample)
{
    return ina226_monitor_read_target(INA226_TARGET_CHARGER, sample);
}
