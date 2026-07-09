/*
 * Project-wide hardware configuration.
 *
 * Centralizes board name, GPIO assignments, bus choices, I2C addresses, and
 * task periods so driver code does not hard-code pin numbers.
 */

#pragma once

#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "driver/spi_master.h"
#include "driver/uart.h"

#define APP_BOARD_NAME "ESP32-S3-DevKitC-1-N32R16"

/* New extension board I2C topology.
 * GPIO8/GPIO9 is the shared hardware I2C bus. Four INA226 modules sit behind
 * one TCA9548A mux so they can all keep the same INA226 address.
 */
#define APP_I2C_MAIN_PORT I2C_NUM_0
#define APP_I2C_MAIN_SDA_GPIO GPIO_NUM_8
#define APP_I2C_MAIN_SCL_GPIO GPIO_NUM_9

#define APP_I2C_FREQ_HZ 400000
#define APP_I2C_BRINGUP_FREQ_HZ 100000

/* TCA9548A mux. A0/A1/A2 are grounded, so the mux address is 0x70. */
#define APP_TCA9548_ADDR 0x70
/* Current expansion-board INA226 channel map. */
#define APP_TCA9548_INA226_CHARGER_CHANNEL 2
#define APP_TCA9548_INA226_SOLAR_CHANNEL 1
#define APP_TCA9548_INA226_SOIL_CHANNEL 4
#define APP_TCA9548_INA226_MODULE_CHANNEL 3
/* Temporary replacement for PZEM: INA226 on inverter DC input or USB DC output. */
#define APP_TCA9548_INA226_OUTPUT_CHANNEL 5

#define APP_BME280_ADDR_PRIMARY 0x76
#define APP_BME280_ADDR_SECONDARY 0x77
#define APP_BH1750_ADDR 0x23
#define APP_BH1750_ADDR_SECONDARY 0x5C
#define APP_DS3231_ADDR 0x68
#define APP_INA226_SOLAR_ADDR 0x40
#define APP_INA226_MODULE_ADDR 0x40
#define APP_INA226_CHARGER_ADDR 0x40
#define APP_INA226_SOIL_ADDR 0x40
#define APP_INA226_OUTPUT_ADDR 0x40
/* Update this if the INA226 board shunt marking is not R100.
 * R100 = 0.1 ohm, R010 = 0.01 ohm.
 */
#define APP_INA226_CHARGER_SHUNT_OHMS 0.1f

/* ILI9488 display uses SPI. The new capacitive touch panel is I2C behind TCA CH7. */
#define APP_LCD_SPI_HOST SPI2_HOST
#define APP_LCD_MOSI_GPIO GPIO_NUM_11
#define APP_LCD_MISO_GPIO GPIO_NUM_13
#define APP_LCD_CLK_GPIO GPIO_NUM_12
#define APP_LCD_CS_GPIO GPIO_NUM_10
#define APP_LCD_DC_GPIO GPIO_NUM_14
#define APP_LCD_RST_GPIO GPIO_NUM_21
#define APP_LCD_BL_GPIO GPIO_NUM_48
#define APP_LCD_BL_ALWAYS_ON 0
#define APP_LCD_BL_ACTIVE_LEVEL 1
#define APP_LCD_HRES 480
#define APP_LCD_VRES 320
#define APP_LCD_SPI_CLOCK_HZ (8 * 1000 * 1000)

/* Capacitive touch: SDA/SCL are behind TCA9548 channel 7. */
#define APP_TOUCH_TCA_CHANNEL 7
#define APP_TOUCH_RST_GPIO GPIO_NUM_1
#define APP_TOUCH_INT_GPIO GPIO_NUM_2
#define APP_TOUCH_FT6X36_ADDR 0x38
#define APP_TOUCH_GT911_ADDR_PRIMARY 0x5D
#define APP_TOUCH_GT911_ADDR_SECONDARY 0x14
#define APP_TOUCH_CST816_ADDR 0x15
#define APP_TOUCH_SWAP_XY 1
#define APP_TOUCH_INVERT_X 1
#define APP_TOUCH_INVERT_Y 0

#define APP_SERVO_1_GPIO GPIO_NUM_16
#define APP_SERVO_2_GPIO GPIO_NUM_18
#define APP_SERVO_3_GPIO GPIO_NUM_NC

#define APP_RELAY_GPIO GPIO_NUM_42
#define APP_RELAY_CONTROL_ARMED 1
#define APP_RELAY_ACTIVE_LEVEL 0
#define APP_FAN_GPIO GPIO_NUM_15
#define APP_FAN_ACTIVE_LEVEL 0

/* Temporary battery estimate; update after the actual battery pack chemistry is confirmed.
 * Defaults are for a 3S lithium pack, so SOC is only a rough display value.
 */
#define APP_BATTERY_CAPACITY_WH 300.0f
#define APP_BATTERY_INITIAL_SOC_PERCENT 72.0f
#define APP_BATTERY_ESTIMATE_EMPTY_V 10.5f
#define APP_BATTERY_ESTIMATE_FULL_V 12.6f
#define APP_OUTPUT_INA226_VOLTAGE_MAX_V 15.0f
#define APP_OUTPUT_INA226_CURRENT_MAX_A 5.0f
#define APP_OUTPUT_INA226_POWER_MAX_W 50.0f
#define APP_ENERGY_LOW_SOC_PERCENT 20.0f
#define APP_ENERGY_RECOVER_SOC_PERCENT 35.0f
#define APP_ENERGY_INTERNAL_WARN_C 45.0f
#define APP_ENERGY_INTERNAL_LIMIT_C 55.0f
#define APP_ENERGY_INTERNAL_RECOVER_C 48.0f
#define APP_ENERGY_MIN_RUNTIME_POWER_W 0.5f

#define APP_MAX98357_BCLK_GPIO GPIO_NUM_4
#define APP_MAX98357_LRC_GPIO GPIO_NUM_5
#define APP_MAX98357_DIN_GPIO GPIO_NUM_6

#define APP_INMP441_BCLK_GPIO GPIO_NUM_4
#define APP_INMP441_LRCLK_GPIO GPIO_NUM_5
#define APP_INMP441_DOUT_GPIO GPIO_NUM_7

#define APP_DS18B20_GPIO GPIO_NUM_47

/* PZEM-017 through MAX3485 RS485.
 * Matches the product manual: RX=39, TX=40, EN=41, 9600 8N1,
 * EN high while transmitting and low while receiving.
 */
#define APP_PZEM_ENABLE 0
#define APP_PZEM_UART_PORT UART_NUM_2
#define APP_PZEM_TX_GPIO GPIO_NUM_40
#define APP_PZEM_RX_GPIO GPIO_NUM_39
#define APP_PZEM_RS485_DE_RE_GPIO GPIO_NUM_41
#define APP_PZEM_RS485_DE_RE_ALT_GPIO GPIO_NUM_NC
#define APP_PZEM_USE_ALT_DE_RE_GPIO 0
#define APP_PZEM_BAUD_RATE 9600
#define APP_PZEM_MODBUS_ADDR 0x01
/* Use hardware UART. Keep TX/RX swap disabled once the board is wired. */
#define APP_PZEM_USE_BITBANG_UART 0
#define APP_PZEM_ENABLE_TXRX_SWAP_DIAG 0
/* During RS485 bring-up, this can keep the serial monitor focused on PZEM only. */
#define APP_PZEM_SERIAL_DEBUG_ONLY 0

#define APP_CLOUD_PERIOD_MS 5000

/* Local web monitor/OTA. The board creates its own SoftAP and does not join
 * an external Wi-Fi network.
 */
#define APP_WEB_OTA_ENABLE 1
#define APP_WEB_OTA_START_DELAY_MS 5000
#define APP_WEB_OTA_AP_SSID "PowerStation-OTA"
#define APP_WEB_OTA_AP_PASSWORD "12345678"
#define APP_WEB_OTA_AP_CHANNEL 6
#define APP_WEB_OTA_AP_MAX_CONN 2

/* Bring-up safety switches. Keep local UI alive even when optional modules fail. */
#define APP_BOOT_SELF_CHECK_ENABLE 0
/* Keep I2C scan disabled while only the LCD/relay are connected. */
#define APP_BOARD_CHECK_ENABLE_I2C_SCAN 0

/* Maintenance mode: only initialize and test the LCD/UI path. */
#define APP_LCD_ONLY_TEST_MODE 0
