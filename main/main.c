/*
 * Application entry point.
 *
 * Initializes core services, keeps relay output safe during boot, and starts
 * the display bring-up flow used while hardware modules are added one by one.
 */

#include "app_config.h"
#include "app_log.h"
#include "app_state.h"
#include "board_check.h"
#include "display_app.h"
#include "energy_manager.h"
#include "peripheral_bringup.h"
#include "pzem_meter.h"
#include "web_ota.h"

#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

static const char *TAG = "power_station";

static void configure_log_output(void)
{
#if APP_PZEM_SERIAL_DEBUG_ONLY
    esp_log_level_set("*", ESP_LOG_NONE);
    esp_log_level_set("pzem_meter", ESP_LOG_INFO);
#endif
}

static void init_nvs(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        APP_LOG_ON_ERROR(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    APP_LOG_ON_ERROR(ret);
}

static void output_force_off_early(gpio_num_t gpio, int active_level, const char *label)
{
    const int off_level = 1 - active_level;

    gpio_set_level(gpio, off_level);
    gpio_config_t output_conf = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = off_level ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = off_level ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    APP_LOG_ON_ERROR(gpio_config(&output_conf));
    gpio_set_level(gpio, off_level);
    ESP_LOGW(TAG, "%s GPIO%d early forced OFF, off_level=%d", label, gpio, off_level);
}

static void start_optional_service(const char *name, esp_err_t err)
{
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "%s ready", name);
    } else {
        ESP_LOGW(TAG, "%s unavailable: %s", name, esp_err_to_name(err));
    }
}

static void relay_force_off_early(void)
{
#if APP_RELAY_CONTROL_ARMED
    output_force_off_early(APP_RELAY_GPIO, APP_RELAY_ACTIVE_LEVEL ? 1 : 0, "Relay");
#endif
}
static void fan_force_off_early(void)
{
    output_force_off_early(APP_FAN_GPIO, APP_FAN_ACTIVE_LEVEL ? 1 : 0, "Fan");
}

void app_main(void)
{
    configure_log_output();

    ESP_LOGI(TAG, "Outdoor power station firmware starting");
    ESP_LOGI(TAG, "Board target: ESP32-S3-DevKitC-1-N32R16");

    relay_force_off_early();
    fan_force_off_early();

    init_nvs();
    app_state_init();

#if APP_LCD_ONLY_TEST_MODE
    ESP_LOGW(TAG, "LCD-only test mode enabled");
    display_app_start();
    while (true) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
#else
#if APP_WEB_OTA_ENABLE
    start_optional_service("web OTA", web_ota_start());
#endif
    display_app_start();
#if !APP_PZEM_SERIAL_DEBUG_ONLY
    start_optional_service("audio/servo bring-up", peripheral_bringup_start());
#endif
#if APP_PZEM_ENABLE
    start_optional_service("PZEM/RS485", pzem_meter_init());
#else
    ESP_LOGW(TAG, "PZEM/RS485 disabled; external output monitor uses INA226 on TCA CH%d",
             APP_TCA9548_INA226_OUTPUT_CHANNEL);
#endif
    vTaskDelay(pdMS_TO_TICKS(10000));

    board_check_run_once();

    energy_manager_start();
#endif
}


