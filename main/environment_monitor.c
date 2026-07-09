/*
 * Ambient environment monitor implementation.
 *
 * Two BH1750 sensors and the BME280 are connected to the upstream GPIO8/GPIO9
 * I2C bus. The BH1750 pair uses ADDR wiring to occupy 0x23 and 0x5C.
 */

#include "environment_monitor.h"

#include "app_config.h"
#include "app_i2c_mux.h"
#include "app_log.h"

#include <string.h>

#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "environment_monitor";

#define BH1750_CMD_POWER_ON 0x01
#define BH1750_CMD_RESET 0x07
#define BH1750_CMD_CONT_HIGH_RES 0x10

#define BME280_REG_CHIP_ID 0xD0
#define BME280_REG_RESET 0xE0
#define BME280_REG_CTRL_HUM 0xF2
#define BME280_REG_STATUS 0xF3
#define BME280_REG_CTRL_MEAS 0xF4
#define BME280_REG_CONFIG 0xF5
#define BME280_REG_DATA 0xF7
#define BME280_REG_CALIB_00 0x88
#define BME280_REG_CALIB_26 0xE1
#define BME280_CHIP_ID 0x60

typedef struct {
    uint16_t dig_t1;
    int16_t dig_t2;
    int16_t dig_t3;
    uint16_t dig_p1;
    int16_t dig_p2;
    int16_t dig_p3;
    int16_t dig_p4;
    int16_t dig_p5;
    int16_t dig_p6;
    int16_t dig_p7;
    int16_t dig_p8;
    int16_t dig_p9;
    uint8_t dig_h1;
    int16_t dig_h2;
    uint8_t dig_h3;
    int16_t dig_h4;
    int16_t dig_h5;
    int8_t dig_h6;
    int32_t t_fine;
} bme280_calib_t;

static i2c_master_dev_handle_t s_bh1750_dev[ENVIRONMENT_BH1750_COUNT];
static uint8_t s_bh1750_addr[ENVIRONMENT_BH1750_COUNT] = {
    APP_BH1750_ADDR,
    APP_BH1750_ADDR_SECONDARY,
};
static bool s_bh1750_ready[ENVIRONMENT_BH1750_COUNT];
static i2c_master_dev_handle_t s_bme280_dev;
static uint8_t s_bme280_addr;
static bool s_bme280_ready;
static bool s_bme280_calib_loaded;
static bme280_calib_t s_bme280_calib;

static uint16_t read_u16_le(const uint8_t *data)
{
    return (uint16_t)data[0] | ((uint16_t)data[1] << 8);
}

static int16_t read_s16_le(const uint8_t *data)
{
    return (int16_t)read_u16_le(data);
}

static esp_err_t add_i2c_device(uint8_t addr, i2c_master_dev_handle_t *dev)
{
    i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = APP_I2C_BRINGUP_FREQ_HZ,
    };
    return i2c_master_bus_add_device(app_i2c_mux_bus(), &dev_config, dev);
}

static esp_err_t i2c_read_reg(i2c_master_dev_handle_t dev, uint8_t reg,
                              uint8_t *data, size_t len)
{
    return i2c_master_transmit_receive(dev, &reg, 1, data, len, 100);
}

static esp_err_t i2c_write_reg(i2c_master_dev_handle_t dev, uint8_t reg, uint8_t value)
{
    uint8_t tx[2] = {reg, value};
    return i2c_master_transmit(dev, tx, sizeof(tx), 100);
}

static esp_err_t bh1750_write_cmd(size_t index, uint8_t cmd)
{
    return i2c_master_transmit(s_bh1750_dev[index], &cmd, 1, 100);
}

static esp_err_t bh1750_init_one(size_t index)
{
    if (index >= ENVIRONMENT_BH1750_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_bh1750_ready[index]) {
        return ESP_OK;
    }

    uint8_t addr = s_bh1750_addr[index];
    if (app_i2c_mux_probe(addr, 50) != ESP_OK) {
        return ESP_ERR_NOT_FOUND;
    }

    ESP_RETURN_ON_ERROR(add_i2c_device(addr, &s_bh1750_dev[index]),
                        TAG, "BH1750-%u add device 0x%02X failed",
                        (unsigned)index + 1, addr);
    APP_LOG_ON_ERROR(bh1750_write_cmd(index, BH1750_CMD_POWER_ON));
    APP_LOG_ON_ERROR(bh1750_write_cmd(index, BH1750_CMD_RESET));
    ESP_RETURN_ON_ERROR(bh1750_write_cmd(index, BH1750_CMD_CONT_HIGH_RES),
                        TAG, "BH1750-%u start continuous mode failed",
                        (unsigned)index + 1);
    vTaskDelay(pdMS_TO_TICKS(180));
    s_bh1750_ready[index] = true;
    ESP_LOGI(TAG, "BH1750-%u ready at 0x%02X", (unsigned)index + 1, addr);
    return ESP_OK;
}

static esp_err_t bh1750_read(size_t index, float *lux)
{
    uint8_t rx[2] = {0};
    if (index >= ENVIRONMENT_BH1750_COUNT || lux == NULL) {
        return ESP_ERR_INVALID_ARG;
    }

    ESP_RETURN_ON_ERROR(i2c_master_receive(s_bh1750_dev[index], rx, sizeof(rx), 100),
                        TAG, "BH1750-%u read failed", (unsigned)index + 1);
    uint16_t raw = ((uint16_t)rx[0] << 8) | rx[1];
    *lux = raw / 1.2f;
    return ESP_OK;
}

static int16_t bme280_read_h4(const uint8_t *h)
{
    int16_t value = (int16_t)((((int16_t)h[3]) << 4) | (h[4] & 0x0F));
    return (value & 0x0800) != 0 ? (int16_t)(value | 0xF000) : value;
}

static int16_t bme280_read_h5(const uint8_t *h)
{
    int16_t value = (int16_t)((((int16_t)h[5]) << 4) | (h[4] >> 4));
    return (value & 0x0800) != 0 ? (int16_t)(value | 0xF000) : value;
}

static esp_err_t bme280_load_calibration(void)
{
    uint8_t t_p[26] = {0};
    uint8_t h[7] = {0};

    ESP_RETURN_ON_ERROR(i2c_read_reg(s_bme280_dev, BME280_REG_CALIB_00,
                                     t_p, sizeof(t_p)),
                        TAG, "BME280 TP calibration read failed");
    ESP_RETURN_ON_ERROR(i2c_read_reg(s_bme280_dev, BME280_REG_CALIB_26,
                                     h, sizeof(h)),
                        TAG, "BME280 H calibration read failed");

    s_bme280_calib.dig_t1 = read_u16_le(&t_p[0]);
    s_bme280_calib.dig_t2 = read_s16_le(&t_p[2]);
    s_bme280_calib.dig_t3 = read_s16_le(&t_p[4]);
    s_bme280_calib.dig_p1 = read_u16_le(&t_p[6]);
    s_bme280_calib.dig_p2 = read_s16_le(&t_p[8]);
    s_bme280_calib.dig_p3 = read_s16_le(&t_p[10]);
    s_bme280_calib.dig_p4 = read_s16_le(&t_p[12]);
    s_bme280_calib.dig_p5 = read_s16_le(&t_p[14]);
    s_bme280_calib.dig_p6 = read_s16_le(&t_p[16]);
    s_bme280_calib.dig_p7 = read_s16_le(&t_p[18]);
    s_bme280_calib.dig_p8 = read_s16_le(&t_p[20]);
    s_bme280_calib.dig_p9 = read_s16_le(&t_p[22]);
    s_bme280_calib.dig_h1 = t_p[25];
    s_bme280_calib.dig_h2 = read_s16_le(&h[0]);
    s_bme280_calib.dig_h3 = h[2];
    s_bme280_calib.dig_h4 = bme280_read_h4(h);
    s_bme280_calib.dig_h5 = bme280_read_h5(h);
    s_bme280_calib.dig_h6 = (int8_t)h[6];
    s_bme280_calib_loaded = true;
    return ESP_OK;
}

static esp_err_t bme280_init(void)
{
    if (s_bme280_ready) {
        return ESP_OK;
    }

    const uint8_t addrs[] = {APP_BME280_ADDR_PRIMARY, APP_BME280_ADDR_SECONDARY};
    for (size_t i = 0; i < sizeof(addrs); i++) {
        uint8_t addr = addrs[i];
        if (app_i2c_mux_probe(addr, 50) != ESP_OK) {
            continue;
        }

        ESP_RETURN_ON_ERROR(add_i2c_device(addr, &s_bme280_dev),
                            TAG, "BME280 add device 0x%02X failed", addr);
        uint8_t chip_id = 0;
        esp_err_t err = i2c_read_reg(s_bme280_dev, BME280_REG_CHIP_ID, &chip_id, 1);
        if (err != ESP_OK || chip_id != BME280_CHIP_ID) {
            APP_LOG_ON_ERROR(i2c_master_bus_rm_device(s_bme280_dev));
            s_bme280_dev = NULL;
            continue;
        }

        s_bme280_addr = addr;
        APP_LOG_ON_ERROR(i2c_write_reg(s_bme280_dev, BME280_REG_RESET, 0xB6));
        vTaskDelay(pdMS_TO_TICKS(5));
        ESP_RETURN_ON_ERROR(bme280_load_calibration(), TAG, "BME280 calibration failed");
        ESP_RETURN_ON_ERROR(i2c_write_reg(s_bme280_dev, BME280_REG_CTRL_HUM, 0x01),
                            TAG, "BME280 ctrl_hum failed");
        ESP_RETURN_ON_ERROR(i2c_write_reg(s_bme280_dev, BME280_REG_CONFIG, 0xA0),
                            TAG, "BME280 config failed");
        ESP_RETURN_ON_ERROR(i2c_write_reg(s_bme280_dev, BME280_REG_CTRL_MEAS, 0x27),
                            TAG, "BME280 ctrl_meas failed");
        vTaskDelay(pdMS_TO_TICKS(50));
        s_bme280_ready = true;
        ESP_LOGI(TAG, "BME280 ready at 0x%02X", s_bme280_addr);
        return ESP_OK;
    }

    return ESP_ERR_NOT_FOUND;
}

static float bme280_compensate_temperature(int32_t adc_t)
{
    int32_t var1 = ((((adc_t >> 3) - ((int32_t)s_bme280_calib.dig_t1 << 1))) *
                    ((int32_t)s_bme280_calib.dig_t2)) >> 11;
    int32_t var2 = (((((adc_t >> 4) - ((int32_t)s_bme280_calib.dig_t1)) *
                      ((adc_t >> 4) - ((int32_t)s_bme280_calib.dig_t1))) >> 12) *
                    ((int32_t)s_bme280_calib.dig_t3)) >> 14;
    s_bme280_calib.t_fine = var1 + var2;
    int32_t temp = (s_bme280_calib.t_fine * 5 + 128) >> 8;
    return temp / 100.0f;
}

static float bme280_compensate_pressure(int32_t adc_p)
{
    int64_t var1 = ((int64_t)s_bme280_calib.t_fine) - 128000;
    int64_t var2 = var1 * var1 * (int64_t)s_bme280_calib.dig_p6;
    var2 += (var1 * (int64_t)s_bme280_calib.dig_p5) << 17;
    var2 += ((int64_t)s_bme280_calib.dig_p4) << 35;
    var1 = ((var1 * var1 * (int64_t)s_bme280_calib.dig_p3) >> 8) +
           ((var1 * (int64_t)s_bme280_calib.dig_p2) << 12);
    var1 = (((((int64_t)1) << 47) + var1) * (int64_t)s_bme280_calib.dig_p1) >> 33;
    if (var1 == 0) {
        return 0.0f;
    }

    int64_t p = 1048576 - adc_p;
    p = (((p << 31) - var2) * 3125) / var1;
    var1 = ((int64_t)s_bme280_calib.dig_p9 * (p >> 13) * (p >> 13)) >> 25;
    var2 = ((int64_t)s_bme280_calib.dig_p8 * p) >> 19;
    p = ((p + var1 + var2) >> 8) + (((int64_t)s_bme280_calib.dig_p7) << 4);
    return p / 25600.0f;
}

static float bme280_compensate_humidity(int32_t adc_h)
{
    int32_t v_x1 = s_bme280_calib.t_fine - 76800;
    v_x1 = (((((adc_h << 14) - (((int32_t)s_bme280_calib.dig_h4) << 20) -
                (((int32_t)s_bme280_calib.dig_h5) * v_x1)) + 16384) >> 15) *
             (((((((v_x1 * ((int32_t)s_bme280_calib.dig_h6)) >> 10) *
                  (((v_x1 * ((int32_t)s_bme280_calib.dig_h3)) >> 11) + 32768)) >> 10) +
                2097152) * ((int32_t)s_bme280_calib.dig_h2) + 8192) >> 14));
    v_x1 -= (((((v_x1 >> 15) * (v_x1 >> 15)) >> 7) *
              ((int32_t)s_bme280_calib.dig_h1)) >> 4);
    if (v_x1 < 0) {
        v_x1 = 0;
    }
    if (v_x1 > 419430400) {
        v_x1 = 419430400;
    }
    return (v_x1 >> 12) / 1024.0f;
}

static esp_err_t bme280_read(environment_sample_t *sample)
{
    if (!s_bme280_calib_loaded) {
        ESP_RETURN_ON_ERROR(bme280_load_calibration(), TAG, "BME280 calibration reload failed");
    }

    uint8_t status = 0;
    for (int i = 0; i < 5; i++) {
        ESP_RETURN_ON_ERROR(i2c_read_reg(s_bme280_dev, BME280_REG_STATUS, &status, 1),
                            TAG, "BME280 status read failed");
        if ((status & 0x08) == 0) {
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(5));
    }

    uint8_t data[8] = {0};
    ESP_RETURN_ON_ERROR(i2c_read_reg(s_bme280_dev, BME280_REG_DATA, data, sizeof(data)),
                        TAG, "BME280 data read failed");

    int32_t adc_p = ((int32_t)data[0] << 12) | ((int32_t)data[1] << 4) | (data[2] >> 4);
    int32_t adc_t = ((int32_t)data[3] << 12) | ((int32_t)data[4] << 4) | (data[5] >> 4);
    int32_t adc_h = ((int32_t)data[6] << 8) | data[7];

    sample->temperature_c = bme280_compensate_temperature(adc_t);
    sample->pressure_hpa = bme280_compensate_pressure(adc_p);
    sample->humidity_percent = bme280_compensate_humidity(adc_h);
    return ESP_OK;
}

esp_err_t environment_monitor_init(void)
{
    ESP_RETURN_ON_ERROR(app_i2c_mux_init(), TAG, "I2C bus init failed");
    if (app_i2c_mux_bus() == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!app_i2c_mux_bus_is_idle()) {
        return ESP_ERR_TIMEOUT;
    }

    bool any_bh1750 = false;
    for (size_t i = 0; i < ENVIRONMENT_BH1750_COUNT; i++) {
        esp_err_t bh_err = bh1750_init_one(i);
        if (bh_err == ESP_OK) {
            any_bh1750 = true;
        } else {
            ESP_LOGW(TAG, "BH1750-%u unavailable at 0x%02X: %s",
                     (unsigned)i + 1, s_bh1750_addr[i], esp_err_to_name(bh_err));
        }
    }

    esp_err_t bme_err = bme280_init();
    if (bme_err != ESP_OK) {
        ESP_LOGW(TAG, "BME280 unavailable: %s", esp_err_to_name(bme_err));
    }

    return (any_bh1750 || bme_err == ESP_OK) ? ESP_OK : ESP_ERR_NOT_FOUND;
}

esp_err_t environment_monitor_read(environment_sample_t *sample)
{
    if (sample == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(sample, 0, sizeof(*sample));

    esp_err_t init_err = environment_monitor_init();

    bool any_bh1750 = false;
    for (size_t i = 0; i < ENVIRONMENT_BH1750_COUNT; i++) {
        sample->bh1750[i].addr = s_bh1750_addr[i];
        if (s_bh1750_ready[i]) {
            sample->bh1750[i].error = bh1750_read(i, &sample->bh1750[i].lux);
            sample->bh1750[i].online = sample->bh1750[i].error == ESP_OK;
            any_bh1750 |= sample->bh1750[i].online;
        } else {
            sample->bh1750[i].error = ESP_ERR_NOT_FOUND;
        }
    }
    sample->bme280_addr = s_bme280_addr;

    if (s_bme280_ready) {
        sample->bme280_error = bme280_read(sample);
        sample->bme280_online = sample->bme280_error == ESP_OK;
    } else {
        sample->bme280_error = ESP_ERR_NOT_FOUND;
    }

    if (any_bh1750 || sample->bme280_online) {
        ESP_LOGI(TAG, "ENV bh1=%s %.1flux bh2=%s %.1flux bme=%s %.1fC %.1f%% %.1fhPa",
                 sample->bh1750[0].online ? "OK" : "NO",
                 sample->bh1750[0].lux,
                 sample->bh1750[1].online ? "OK" : "NO",
                 sample->bh1750[1].lux,
                 sample->bme280_online ? "OK" : "NO",
                 sample->temperature_c,
                 sample->humidity_percent,
                 sample->pressure_hpa);
        return ESP_OK;
    }

    return init_err != ESP_OK ? init_err : ESP_ERR_NOT_FOUND;
}
