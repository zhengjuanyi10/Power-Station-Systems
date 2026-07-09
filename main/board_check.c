/*
 * Safe board verification.
 *
 * Prints the current GPIO plan and scans hardware I2C buses without toggling
 * relays, fans, servos, or other actuators.
 */

#include "board_check.h"

#include "app_config.h"
#include "sensor_bus.h"

#include "esp_log.h"

static const char *TAG = "board_check";

void board_check_run_once(void)
{
    ESP_LOGI(TAG, "===== Safe board check start =====");
    ESP_LOGI(TAG, "Board: %s", APP_BOARD_NAME);

    ESP_LOGI(TAG, "LCD SPI: SCK=%d MOSI=%d MISO=%d CS=%d DC=%d RST=%d BL=%d",
             APP_LCD_CLK_GPIO, APP_LCD_MOSI_GPIO, APP_LCD_MISO_GPIO,
             APP_LCD_CS_GPIO, APP_LCD_DC_GPIO, APP_LCD_RST_GPIO, APP_LCD_BL_GPIO);
    ESP_LOGI(TAG, "Capacitive touch: TCA_CH=%d RST=%d INT=%d",
             APP_TOUCH_TCA_CHANNEL, APP_TOUCH_RST_GPIO, APP_TOUCH_INT_GPIO);

    ESP_LOGI(TAG, "PZEM/RS485: UART=%d TX=%d RX=%d DE_RE=%d baud=%d",
             APP_PZEM_UART_PORT, APP_PZEM_TX_GPIO, APP_PZEM_RX_GPIO,
             APP_PZEM_RS485_DE_RE_GPIO, APP_PZEM_BAUD_RATE);
    ESP_LOGI(TAG, "Actuators not toggled: fan=%d relay=%d servo1=%d servo2=%d servo3=%d",
             APP_FAN_GPIO, APP_RELAY_GPIO, APP_SERVO_1_GPIO, APP_SERVO_2_GPIO,
             APP_SERVO_3_GPIO);

#if APP_BOARD_CHECK_ENABLE_I2C_SCAN
    ESP_LOGI(TAG, "Expected I2C addresses may include INA226 0x40/0x44, BH1750 0x23, BME280 0x76/0x77, DS3231 0x68");
    sensor_bus_scan_all();
#else
    ESP_LOGI(TAG, "I2C scan skipped: APP_BOARD_CHECK_ENABLE_I2C_SCAN=0");
#endif

    ESP_LOGI(TAG, "===== Safe board check end =====");
}
