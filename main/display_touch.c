/*
 * Capacitive touch sampling through TCA9548A channel 7.
 *
 * Supported bring-up protocols:
 * - FT6x36 / FT6236 / FT6336 at 0x38
 * - GT911 at 0x5D or 0x14
 * - CST816-style register map at 0x15
 */

#include "display_touch.h"

#include "app_config.h"
#include "app_i2c_mux.h"
#include "app_log.h"

#include <string.h>

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "display_touch";

#define TOUCH_LOG_PERIOD_MS 500
#define TOUCH_INIT_RETRY_MS 1000
#define TOUCH_I2C_TIMEOUT_MS 25
#define TOUCH_RESET_FAIL_COUNT 5
#define GT911_STATUS_REG 0x814E
#define GT911_POINT1_REG 0x8150

typedef enum {
    TOUCH_CONTROLLER_NONE = 0,
    TOUCH_CONTROLLER_FT6X36,
    TOUCH_CONTROLLER_GT911,
    TOUCH_CONTROLLER_CST816,
} touch_controller_t;

static TickType_t s_last_touch_log_tick;
static i2c_master_dev_handle_t s_touch_dev;
static touch_controller_t s_controller;
static uint8_t s_touch_addr;
static bool s_touch_initialized;
static esp_err_t s_touch_init_err = ESP_ERR_INVALID_STATE;
static TickType_t s_last_touch_init_fail_tick;
static uint8_t s_touch_read_fail_count;

static const char *touch_controller_name(void)
{
    switch (s_controller) {
    case TOUCH_CONTROLLER_FT6X36: return "FT6X36";
    case TOUCH_CONTROLLER_GT911: return "GT911";
    case TOUCH_CONTROLLER_CST816: return "CST816";
    default: return "NONE";
    }
}

static void touch_transform(uint16_t raw_x, uint16_t raw_y, uint16_t *screen_x,
                            uint16_t *screen_y)
{
    int x = raw_x;
    int y = raw_y;

#if APP_TOUCH_SWAP_XY
    int tmp = x;
    x = y;
    y = tmp;
#endif
#if APP_TOUCH_INVERT_X
    x = APP_LCD_HRES - 1 - x;
#endif
#if APP_TOUCH_INVERT_Y
    y = APP_LCD_VRES - 1 - y;
#endif

    if (x < 0) {
        x = 0;
    } else if (x >= APP_LCD_HRES) {
        x = APP_LCD_HRES - 1;
    }
    if (y < 0) {
        y = 0;
    } else if (y >= APP_LCD_VRES) {
        y = APP_LCD_VRES - 1;
    }

    *screen_x = (uint16_t)x;
    *screen_y = (uint16_t)y;
}

static esp_err_t touch_select_channel(void)
{
    return app_i2c_mux_select(APP_TOUCH_TCA_CHANNEL);
}

static void touch_reset_state(void)
{
    if (s_touch_dev != NULL) {
        APP_LOG_ON_ERROR(i2c_master_bus_rm_device(s_touch_dev));
        s_touch_dev = NULL;
    }
    s_controller = TOUCH_CONTROLLER_NONE;
    s_touch_addr = 0;
    s_touch_initialized = false;
    s_touch_init_err = ESP_ERR_INVALID_STATE;
    s_last_touch_init_fail_tick = 0;
    s_touch_read_fail_count = 0;
}

static esp_err_t touch_mark_init_failed(esp_err_t err)
{
    s_touch_init_err = err;
    s_touch_initialized = false;
    s_last_touch_init_fail_tick = xTaskGetTickCount();
    return err;
}

static esp_err_t touch_add_device(uint8_t addr)
{
    if (s_touch_dev != NULL) {
        APP_LOG_ON_ERROR(i2c_master_bus_rm_device(s_touch_dev));
        s_touch_dev = NULL;
    }

    i2c_device_config_t dev_config = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = addr,
        .scl_speed_hz = APP_I2C_BRINGUP_FREQ_HZ,
    };
    ESP_RETURN_ON_ERROR(i2c_master_bus_add_device(app_i2c_mux_bus(), &dev_config,
                                                  &s_touch_dev),
                        TAG, "touch add device 0x%02X failed", addr);
    s_touch_addr = addr;
    return ESP_OK;
}

static esp_err_t touch_read_reg8(uint8_t reg, uint8_t *data, size_t len)
{
    ESP_RETURN_ON_ERROR(touch_select_channel(), TAG, "select touch channel failed");
    return i2c_master_transmit_receive(s_touch_dev, &reg, 1, data, len,
                                       TOUCH_I2C_TIMEOUT_MS);
}

static esp_err_t touch_read_reg16(uint16_t reg, uint8_t *data, size_t len)
{
    uint8_t tx[2] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF)};
    ESP_RETURN_ON_ERROR(touch_select_channel(), TAG, "select touch channel failed");
    return i2c_master_transmit_receive(s_touch_dev, tx, sizeof(tx), data, len,
                                       TOUCH_I2C_TIMEOUT_MS);
}

static esp_err_t touch_write_reg16_u8(uint16_t reg, uint8_t value)
{
    uint8_t tx[3] = {(uint8_t)(reg >> 8), (uint8_t)(reg & 0xFF), value};
    ESP_RETURN_ON_ERROR(touch_select_channel(), TAG, "select touch channel failed");
    return i2c_master_transmit(s_touch_dev, tx, sizeof(tx), TOUCH_I2C_TIMEOUT_MS);
}

static void touch_gpio_init_and_reset(void)
{
    gpio_config_t rst_conf = {
        .pin_bit_mask = 1ULL << APP_TOUCH_RST_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    APP_LOG_ON_ERROR(gpio_config(&rst_conf));

    gpio_config_t int_conf = {
        .pin_bit_mask = 1ULL << APP_TOUCH_INT_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    APP_LOG_ON_ERROR(gpio_config(&int_conf));

    gpio_set_level(APP_TOUCH_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(20));
    gpio_set_level(APP_TOUCH_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(150));
}

static esp_err_t touch_detect_one(uint8_t addr, touch_controller_t controller)
{
    ESP_RETURN_ON_ERROR(touch_select_channel(), TAG, "select touch channel failed");
    esp_err_t err = app_i2c_mux_probe(addr, 50);
    if (err != ESP_OK) {
        return err;
    }

    ESP_RETURN_ON_ERROR(touch_add_device(addr), TAG, "attach touch device failed");
    s_controller = controller;
    ESP_LOGW(TAG, "Capacitive touch detected: %s addr=0x%02X TCA_CH=%u INT=%d RST=%d",
             touch_controller_name(), addr, APP_TOUCH_TCA_CHANNEL,
             APP_TOUCH_INT_GPIO, APP_TOUCH_RST_GPIO);
    return ESP_OK;
}

static esp_err_t touch_init(void)
{
    if (s_touch_initialized) {
        return ESP_OK;
    }
    if (s_last_touch_init_fail_tick != 0) {
        TickType_t now = xTaskGetTickCount();
        if (now - s_last_touch_init_fail_tick < pdMS_TO_TICKS(TOUCH_INIT_RETRY_MS)) {
            return s_touch_init_err;
        }
    }

    touch_gpio_init_and_reset();

    esp_err_t err = app_i2c_mux_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Touch I2C/TCA init failed: %s", esp_err_to_name(err));
        return touch_mark_init_failed(err);
    }

    err = touch_select_channel();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "Touch TCA channel %u select failed: %s",
                 APP_TOUCH_TCA_CHANNEL, esp_err_to_name(err));
        return touch_mark_init_failed(err);
    }

    if (touch_detect_one(APP_TOUCH_FT6X36_ADDR, TOUCH_CONTROLLER_FT6X36) == ESP_OK ||
        touch_detect_one(APP_TOUCH_GT911_ADDR_PRIMARY, TOUCH_CONTROLLER_GT911) == ESP_OK ||
        touch_detect_one(APP_TOUCH_GT911_ADDR_SECONDARY, TOUCH_CONTROLLER_GT911) == ESP_OK ||
        touch_detect_one(APP_TOUCH_CST816_ADDR, TOUCH_CONTROLLER_CST816) == ESP_OK) {
        s_touch_init_err = ESP_OK;
        s_touch_initialized = true;
        s_last_touch_init_fail_tick = 0;
        s_touch_read_fail_count = 0;
        return ESP_OK;
    }

    s_controller = TOUCH_CONTROLLER_NONE;
    ESP_LOGW(TAG, "No capacitive touch controller found on TCA channel %u; tried 0x%02X/0x%02X/0x%02X/0x%02X",
             APP_TOUCH_TCA_CHANNEL, APP_TOUCH_FT6X36_ADDR,
             APP_TOUCH_GT911_ADDR_PRIMARY, APP_TOUCH_GT911_ADDR_SECONDARY,
             APP_TOUCH_CST816_ADDR);
    return touch_mark_init_failed(ESP_ERR_NOT_FOUND);
}


esp_err_t display_touch_scan_channel(uint8_t *first_addr, size_t *found_count)
{
    if (first_addr != NULL) {
        *first_addr = 0;
    }
    if (found_count != NULL) {
        *found_count = 0;
    }

    esp_err_t err = app_i2c_mux_init();
    if (err != ESP_OK) {
        return err;
    }
    err = touch_select_channel();
    if (err != ESP_OK) {
        return err;
    }

    size_t count = 0;
    uint8_t first = 0;
    for (uint8_t addr = 0x03; addr <= 0x77; addr++) {
        if (app_i2c_mux_probe(addr, 30) == ESP_OK) {
            if (count == 0) {
                first = addr;
            }
            count++;
        }
    }

    if (first_addr != NULL) {
        *first_addr = first;
    }
    if (found_count != NULL) {
        *found_count = count;
    }
    return count > 0 ? ESP_OK : ESP_ERR_NOT_FOUND;
}
void display_touch_boot_probe(void)
{
    ESP_LOGW(TAG, "Capacitive touch configured: SDA/SCL via TCA CH%u, INT=%d, RST=%d",
             APP_TOUCH_TCA_CHANNEL, APP_TOUCH_INT_GPIO, APP_TOUCH_RST_GPIO);
}

bool display_touch_raw_pair_usable(uint16_t raw_x, uint16_t raw_y)
{
    return raw_x < APP_LCD_HRES && raw_y < APP_LCD_VRES;
}

bool display_touch_raw_values_to_screen(uint16_t raw_x, uint16_t raw_y,
                                        int *screen_x, int *screen_y)
{
    if (!display_touch_raw_pair_usable(raw_x, raw_y)) {
        return false;
    }
    *screen_x = raw_x;
    *screen_y = raw_y;
    return true;
}

static esp_err_t touch_read_ft_like(touch_sample_t *sample)
{
    uint8_t status = 0;
    ESP_RETURN_ON_ERROR(touch_read_reg8(0x02, &status, 1), TAG, "touch status read failed");

    uint8_t points = status & 0x0F;
    if (points == 0) {
        sample->pressed = false;
        return ESP_OK;
    }

    uint8_t data[4] = {0};
    ESP_RETURN_ON_ERROR(touch_read_reg8(0x03, data, sizeof(data)), TAG, "touch point read failed");

    uint16_t raw_x = (uint16_t)(((data[0] & 0x0F) << 8) | data[1]);
    uint16_t raw_y = (uint16_t)(((data[2] & 0x0F) << 8) | data[3]);
    touch_transform(raw_x, raw_y, &sample->raw_x, &sample->raw_y);
    sample->pressed = true;
    sample->pressure = points;
    sample->x_rx[0] = data[0];
    sample->x_rx[1] = data[1];
    sample->y_rx[0] = data[2];
    sample->y_rx[1] = data[3];
    return ESP_OK;
}

static esp_err_t touch_read_gt911(touch_sample_t *sample)
{
    uint8_t status = 0;
    ESP_RETURN_ON_ERROR(touch_read_reg16(GT911_STATUS_REG, &status, 1),
                        TAG, "GT911 status read failed");

    uint8_t points = status & 0x0F;
    if ((status & 0x80) == 0 || points == 0) {
        sample->pressed = false;
        return ESP_OK;
    }

    uint8_t data[8] = {0};
    esp_err_t err = touch_read_reg16(GT911_POINT1_REG, data, sizeof(data));
    (void)touch_write_reg16_u8(GT911_STATUS_REG, 0x00);
    ESP_RETURN_ON_ERROR(err, TAG, "GT911 point read failed");

    uint16_t raw_x = (uint16_t)data[1] << 8 | data[0];
    uint16_t raw_y = (uint16_t)data[3] << 8 | data[2];
    touch_transform(raw_x, raw_y, &sample->raw_x, &sample->raw_y);
    sample->pressed = true;
    sample->pressure = points;
    sample->x_rx[0] = data[0];
    sample->x_rx[1] = data[1];
    sample->y_rx[0] = data[2];
    sample->y_rx[1] = data[3];
    return ESP_OK;
}

esp_err_t display_touch_read_sample(touch_sample_t *sample)
{
    memset(sample, 0, sizeof(*sample));
    sample->irq_level = gpio_get_level(APP_TOUCH_INT_GPIO);
    sample->i2c_addr = s_touch_addr;

    esp_err_t err = touch_init();
    if (err != ESP_OK) {
        sample->last_error = err;
        sample->online = false;
        return err;
    }

    sample->online = true;
    sample->irq_level = gpio_get_level(APP_TOUCH_INT_GPIO);
    sample->i2c_addr = s_touch_addr;

    switch (s_controller) {
    case TOUCH_CONTROLLER_FT6X36:
    case TOUCH_CONTROLLER_CST816:
        err = touch_read_ft_like(sample);
        break;
    case TOUCH_CONTROLLER_GT911:
        err = touch_read_gt911(sample);
        break;
    default:
        err = ESP_ERR_NOT_FOUND;
        break;
    }

    sample->last_error = err;
    if (err != ESP_OK) {
        sample->online = false;
        sample->pressed = false;
        if (s_touch_read_fail_count < UINT8_MAX) {
            s_touch_read_fail_count++;
        }
        ESP_LOGW(TAG, "Touch read failed %u/%u: %s",
                 s_touch_read_fail_count, TOUCH_RESET_FAIL_COUNT,
                 esp_err_to_name(err));
        if (s_touch_read_fail_count >= TOUCH_RESET_FAIL_COUNT) {
            ESP_LOGW(TAG, "Touch read failed repeatedly, re-detect on next retry");
            touch_reset_state();
        }
    } else {
        s_touch_read_fail_count = 0;
    }
    return err;
}

void display_touch_log_sample(const touch_sample_t *sample)
{
    TickType_t now = xTaskGetTickCount();
    if (now - s_last_touch_log_tick < pdMS_TO_TICKS(TOUCH_LOG_PERIOD_MS)) {
        return;
    }
    s_last_touch_log_tick = now;

    if (sample == NULL || !sample->online) {
        ESP_LOGW(TAG, "TOUCH offline ctrl=%s addr=0x%02X err=%s",
                 touch_controller_name(), s_touch_addr,
                 sample == NULL ? "null" : esp_err_to_name(sample->last_error));
        return;
    }

    ESP_LOGI(TAG,
             "TOUCH %s ctrl=%s addr=0x%02X irq=%d x=%u y=%u p=%u rx=%02X %02X/%02X %02X",
             sample->pressed ? "DOWN" : "UP",
             touch_controller_name(), sample->i2c_addr, sample->irq_level,
             sample->raw_x, sample->raw_y, sample->pressure,
             sample->x_rx[0], sample->x_rx[1], sample->y_rx[0], sample->y_rx[1]);
}

void display_touch_calibration_run(void)
{
    esp_err_t err = touch_init();
    if (err == ESP_OK) {
        ESP_LOGW(TAG, "Capacitive touch ready; calibration skipped");
    } else {
        ESP_LOGW(TAG, "Capacitive touch not ready; UI will keep retrying: %s",
                 esp_err_to_name(err));
    }
}
