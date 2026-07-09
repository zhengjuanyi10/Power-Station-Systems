/*
 * PZEM/RS485 communication.
 *
 * Uses Modbus RTU over the MAX3485 RS485 transceiver. This follows the product
 * manual: 9600 8N1, EN high for TX, EN low for RX, function 0x04,
 * register 0x0000, count 8.
 */

#include "pzem_meter.h"

#include "app_config.h"
#include "app_log.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "pzem_meter";

#define PZEM_INPUT_REG_BASE 0x0000
#define PZEM_DC_REG_COUNT 8
#define PZEM_DC_REG_PARSE_MIN 6
#define PZEM_RESPONSE_TIMEOUT_MS 1000
#define PZEM_SCAN_RESPONSE_TIMEOUT_MS 1000
#define PZEM_TX_DONE_TIMEOUT_MS 40
#define PZEM_RX_BUFFER_SIZE 32
#define PZEM_SCAN_ADDR_MAX 10
#define PZEM_UART_BIT_US (1000000 / APP_PZEM_BAUD_RATE)
#define PZEM_DIRECTION_COUNT 2
#define PZEM_UART_PROFILE_COUNT 1
#if APP_PZEM_ENABLE_TXRX_SWAP_DIAG
#define PZEM_TRANSPORT_COUNT 2
#else
#define PZEM_TRANSPORT_COUNT 1
#endif

static bool s_initialized;
static uint8_t s_active_addr;
static size_t s_active_transport = SIZE_MAX;
static size_t s_active_direction = SIZE_MAX;
static size_t s_active_uart_profile = SIZE_MAX;
static size_t s_configured_uart_profile = SIZE_MAX;
static size_t s_configured_transport = SIZE_MAX;
static bool s_configured_native_rs485;
static pzem_meter_diag_t s_diag;
#if APP_PZEM_USE_BITBANG_UART
static portMUX_TYPE s_bitbang_mux = portMUX_INITIALIZER_UNLOCKED;
#endif

typedef struct {
    const char *name;
    gpio_num_t tx_gpio;
    gpio_num_t rx_gpio;
} pzem_transport_t;

typedef struct {
    const char *name;
    uart_stop_bits_t stop_bits;
} pzem_uart_profile_t;

typedef struct {
    const char *name;
    bool native_rs485;
    int tx_level;
    int rx_level;
    uint32_t inverse_mask;
} pzem_direction_t;

static const pzem_transport_t s_transports[PZEM_TRANSPORT_COUNT] = {
    {"normal", APP_PZEM_TX_GPIO, APP_PZEM_RX_GPIO},
#if APP_PZEM_ENABLE_TXRX_SWAP_DIAG
    {"swap-txrx", APP_PZEM_RX_GPIO, APP_PZEM_TX_GPIO},
#endif
};

static const pzem_direction_t s_directions[PZEM_DIRECTION_COUNT] = {
    {"gpio-low-tx", false, 0, 1, 0},
    {"gpio-high-tx", false, 1, 0, 0},
};

static const pzem_uart_profile_t s_uart_profiles[PZEM_UART_PROFILE_COUNT] = {
    {"8N1", UART_STOP_BITS_1},
};

static uint16_t modbus_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            if ((crc & 0x0001) != 0) {
                crc = (crc >> 1) ^ 0xA001;
            } else {
                crc >>= 1;
            }
        }
    }
    return crc;
}

static uint16_t read_be16(const uint8_t *data)
{
    return ((uint16_t)data[0] << 8) | data[1];
}

static int safe_gpio_level(gpio_num_t gpio)
{
    if (gpio == GPIO_NUM_NC || gpio < 0) {
        return -1;
    }
    return gpio_get_level(gpio);
}

static bool pzem_use_alt_de_gpio(void)
{
#if APP_PZEM_USE_ALT_DE_RE_GPIO
    return APP_PZEM_RS485_DE_RE_ALT_GPIO != GPIO_NUM_NC;
#else
    return false;
#endif
}

static int pzem_alt_de_level(void)
{
    return pzem_use_alt_de_gpio() ? safe_gpio_level(APP_PZEM_RS485_DE_RE_ALT_GPIO) : -1;
}

static int pzem_primary_de_level(void)
{
    return safe_gpio_level(APP_PZEM_RS485_DE_RE_GPIO);
}

#if APP_PZEM_USE_BITBANG_UART
static void pzem_bitbang_write_byte(gpio_num_t tx_gpio, uint8_t value)
{
    gpio_set_level(tx_gpio, 0);
    esp_rom_delay_us(PZEM_UART_BIT_US);

    for (int bit = 0; bit < 8; bit++) {
        gpio_set_level(tx_gpio, (value >> bit) & 0x01);
        esp_rom_delay_us(PZEM_UART_BIT_US);
    }

    gpio_set_level(tx_gpio, 1);
    esp_rom_delay_us(PZEM_UART_BIT_US);
}

static void pzem_bitbang_write(gpio_num_t tx_gpio, const uint8_t *data, size_t len)
{
    portENTER_CRITICAL(&s_bitbang_mux);
    gpio_set_level(tx_gpio, 1);
    esp_rom_delay_us(PZEM_UART_BIT_US);
    for (size_t i = 0; i < len; i++) {
        pzem_bitbang_write_byte(tx_gpio, data[i]);
    }
    portEXIT_CRITICAL(&s_bitbang_mux);
}

static bool pzem_bitbang_read_byte(gpio_num_t rx_gpio, uint8_t *value,
                                   int64_t deadline_us, bool *low_seen)
{
    while (gpio_get_level(rx_gpio) != 0) {
        if (esp_timer_get_time() >= deadline_us) {
            return false;
        }
    }
    if (low_seen != NULL) {
        *low_seen = true;
    }

    esp_rom_delay_us(PZEM_UART_BIT_US + PZEM_UART_BIT_US / 2);

    uint8_t byte = 0;
    for (int bit = 0; bit < 8; bit++) {
        if (gpio_get_level(rx_gpio) != 0) {
            byte |= (uint8_t)(1U << bit);
        }
        esp_rom_delay_us(PZEM_UART_BIT_US);
    }

    esp_rom_delay_us(PZEM_UART_BIT_US / 2);
    *value = byte;
    return true;
}

static int pzem_bitbang_read(gpio_num_t rx_gpio, uint8_t *response,
                             size_t expected, uint32_t timeout_ms, bool *low_seen)
{
    const int64_t deadline_us = esp_timer_get_time() + ((int64_t)timeout_ms * 1000);
    int got = 0;

    if (low_seen != NULL) {
        *low_seen = false;
    }

    while (got < (int)expected) {
        if (!pzem_bitbang_read_byte(rx_gpio, &response[got], deadline_us, low_seen)) {
            break;
        }
        got++;
    }
    return got;
}
#endif

static void pzem_format_hex(const uint8_t *data, size_t len, char *out, size_t out_len)
{
    size_t offset = 0;

    if (out_len == 0) {
        return;
    }
    out[0] = '\0';
    for (size_t i = 0; i < len; i++) {
        int written = snprintf(&out[offset], out_len - offset, "%02X%s",
                               data[i], i + 1 == len ? "" : " ");
        if (written <= 0) {
            break;
        }
        offset += (size_t)written;
        if (offset >= out_len) {
            out[out_len - 1] = '\0';
            break;
        }
    }
}

static void pzem_log_raw_bytes(const char *prefix, const uint8_t *data, int len)
{
    char hex[128];
    pzem_format_hex(data, len > 0 ? (size_t)len : 0, hex, sizeof(hex));
    ESP_LOGW(TAG, "%s len=%d hex=%s", prefix, len, len > 0 ? hex : "none");
}

static esp_err_t pzem_set_transport(size_t transport_index, bool native_rs485)
{
    if (transport_index >= PZEM_TRANSPORT_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
#if APP_PZEM_USE_BITBANG_UART
    (void)native_rs485;
    if (s_configured_transport == transport_index &&
        !s_configured_native_rs485) {
        return ESP_OK;
    }

    const pzem_transport_t *transport = &s_transports[transport_index];
    gpio_config_t tx_config = {
        .pin_bit_mask = 1ULL << transport->tx_gpio,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&tx_config), TAG, "PZEM bitbang TX GPIO config failed");
    ESP_RETURN_ON_ERROR(gpio_set_level(transport->tx_gpio, 1), TAG, "PZEM bitbang TX idle failed");

    gpio_config_t rx_config = {
        .pin_bit_mask = 1ULL << transport->rx_gpio,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&rx_config), TAG, "PZEM bitbang RX GPIO config failed");

    ESP_LOGI(TAG, "PZEM bitbang pins %s: TX=%d RX=%d DE=%d ALT=%d baud=%d",
             transport->name, transport->tx_gpio, transport->rx_gpio,
             APP_PZEM_RS485_DE_RE_GPIO, APP_PZEM_RS485_DE_RE_ALT_GPIO,
             APP_PZEM_BAUD_RATE);
    s_configured_transport = transport_index;
    s_configured_native_rs485 = false;
    return ESP_OK;
#else
    if (s_configured_transport == transport_index &&
        s_configured_native_rs485 == native_rs485) {
        return ESP_OK;
    }

    const pzem_transport_t *transport = &s_transports[transport_index];
    esp_err_t err = uart_set_pin(APP_PZEM_UART_PORT, transport->tx_gpio,
                                 transport->rx_gpio,
                                 native_rs485 ? APP_PZEM_RS485_DE_RE_GPIO : UART_PIN_NO_CHANGE,
                                 UART_PIN_NO_CHANGE);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "PZEM UART pins %s %s: TX=%d RX=%d DE=%d ALT=%d",
                 transport->name, native_rs485 ? "native-rts" : "manual-gpio",
                 transport->tx_gpio, transport->rx_gpio,
                 APP_PZEM_RS485_DE_RE_GPIO, APP_PZEM_RS485_DE_RE_ALT_GPIO);
        s_configured_transport = transport_index;
        s_configured_native_rs485 = native_rs485;
    }
    return err;
#endif
}

#if !APP_PZEM_USE_BITBANG_UART
static esp_err_t pzem_set_uart_profile(size_t profile_index)
{
    if (profile_index >= PZEM_UART_PROFILE_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    if (s_configured_uart_profile == profile_index) {
        return ESP_OK;
    }

    uart_config_t config = {
        .baud_rate = APP_PZEM_BAUD_RATE,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = s_uart_profiles[profile_index].stop_bits,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };
    ESP_RETURN_ON_ERROR(uart_param_config(APP_PZEM_UART_PORT, &config),
                        TAG, "PZEM UART profile config failed");
    s_configured_uart_profile = profile_index;
    return ESP_OK;
}
#endif

static void pzem_diag_set_attempt(const pzem_transport_t *transport,
                                  const pzem_direction_t *direction,
                                  const char *uart_profile_name,
                                  uint8_t addr, uint8_t func,
                                  uint16_t reg, uint16_t count,
                                  size_t expected)
{
    s_diag.initialized = s_initialized;
    s_diag.online = false;
    s_diag.last_error = ESP_ERR_TIMEOUT;
    s_diag.last_addr = addr;
    s_diag.last_func = func;
    s_diag.last_reg = reg;
    s_diag.last_count = count;
    s_diag.last_rx_bytes = 0;
    s_diag.expected_rx_bytes = (int)expected;
    s_diag.rx_idle_level = -1;
    s_diag.rx_low_seen = false;
    snprintf(s_diag.transport, sizeof(s_diag.transport), "%s", uart_profile_name);
    snprintf(s_diag.direction, sizeof(s_diag.direction), "%s", direction->name);
    snprintf(s_diag.rx_hex, sizeof(s_diag.rx_hex), "none");
}

static void pzem_diag_set_response(const uint8_t *response, int got, size_t expected,
                                   esp_err_t err)
{
    s_diag.last_error = err;
    s_diag.last_rx_bytes = got;
    s_diag.expected_rx_bytes = (int)expected;
    if (got > 0) {
        pzem_format_hex(response, (size_t)got, s_diag.rx_hex, sizeof(s_diag.rx_hex));
    } else {
        snprintf(s_diag.rx_hex, sizeof(s_diag.rx_hex), "none");
    }
}

void pzem_meter_get_diagnostic(pzem_meter_diag_t *diag)
{
    if (diag == NULL) {
        return;
    }
    *diag = s_diag;
    diag->initialized = s_initialized;
    diag->online = s_diag.online && s_active_addr != 0;
    diag->active_addr = s_active_addr;
}

static esp_err_t pzem_set_direction(size_t direction_index, bool transmit)
{
    if (direction_index >= PZEM_DIRECTION_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    const pzem_direction_t *direction = &s_directions[direction_index];
    int level = transmit ? direction->tx_level : direction->rx_level;
    ESP_RETURN_ON_ERROR(gpio_set_level(APP_PZEM_RS485_DE_RE_GPIO, level),
                        TAG, "PZEM EN level set failed");
    if (pzem_use_alt_de_gpio()) {
        ESP_RETURN_ON_ERROR(gpio_set_level(APP_PZEM_RS485_DE_RE_ALT_GPIO, level),
                            TAG, "PZEM ALT EN level set failed");
    }
    esp_rom_delay_us(200);
    return ESP_OK;
}

static esp_err_t pzem_config_de_gpio(gpio_num_t gpio)
{
    gpio_reset_pin(gpio);
    gpio_config_t en_config = {
        .pin_bit_mask = 1ULL << gpio,
        .mode = GPIO_MODE_INPUT_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    return gpio_config(&en_config);
}

static esp_err_t pzem_log_de_self_test(void)
{
    ESP_LOGW(TAG, "PZEM EN self-test start: primary=%d alt=%d",
             APP_PZEM_RS485_DE_RE_GPIO,
             pzem_use_alt_de_gpio() ? APP_PZEM_RS485_DE_RE_ALT_GPIO : GPIO_NUM_NC);

    (void)gpio_set_level(APP_PZEM_RS485_DE_RE_GPIO, 0);
    if (pzem_use_alt_de_gpio()) {
        (void)gpio_set_level(APP_PZEM_RS485_DE_RE_ALT_GPIO, 0);
    }
    esp_rom_delay_us(500);
    ESP_LOGW(TAG, "PZEM EN self-test LOW: primary=%d alt=%d",
             safe_gpio_level(APP_PZEM_RS485_DE_RE_GPIO), pzem_alt_de_level());

    (void)gpio_set_level(APP_PZEM_RS485_DE_RE_GPIO, 1);
    if (pzem_use_alt_de_gpio()) {
        (void)gpio_set_level(APP_PZEM_RS485_DE_RE_ALT_GPIO, 1);
    }
    esp_rom_delay_us(500);
    ESP_LOGW(TAG, "PZEM EN self-test HIGH: primary=%d alt=%d",
             safe_gpio_level(APP_PZEM_RS485_DE_RE_GPIO), pzem_alt_de_level());

    if (safe_gpio_level(APP_PZEM_RS485_DE_RE_GPIO) != 1) {
        s_diag.initialized = false;
        s_diag.online = false;
        s_diag.last_error = ESP_ERR_INVALID_STATE;
        snprintf(s_diag.transport, sizeof(s_diag.transport), "en-test");
        snprintf(s_diag.direction, sizeof(s_diag.direction), "GPIO%d stuck",
                 APP_PZEM_RS485_DE_RE_GPIO);
        snprintf(s_diag.rx_hex, sizeof(s_diag.rx_hex), "DE_HIGH_FAIL");
        ESP_LOGE(TAG, "PZEM EN GPIO%d cannot read HIGH. Check EN wiring or pin conflict.",
                 APP_PZEM_RS485_DE_RE_GPIO);
        return ESP_ERR_INVALID_STATE;
    }

    return ESP_OK;
}

esp_err_t pzem_meter_init(void)
{
    if (s_initialized) {
        return ESP_OK;
    }

    esp_err_t err = ESP_OK;

#if !APP_PZEM_USE_BITBANG_UART
    err = uart_driver_install(APP_PZEM_UART_PORT, 512, 0, 0, NULL, 0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "PZEM UART driver install failed: %s", esp_err_to_name(err));
        return err;
    }
    err = pzem_set_uart_profile(0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "PZEM UART config failed: %s", esp_err_to_name(err));
        return err;
    }
    err = pzem_set_transport(0, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "PZEM UART pin config failed: %s", esp_err_to_name(err));
        return err;
    }
#endif

    err = pzem_config_de_gpio(APP_PZEM_RS485_DE_RE_GPIO);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "PZEM EN GPIO config failed: %s", esp_err_to_name(err));
        return err;
    }
    if (pzem_use_alt_de_gpio()) {
        err = pzem_config_de_gpio(APP_PZEM_RS485_DE_RE_ALT_GPIO);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "PZEM ALT EN GPIO config failed: %s", esp_err_to_name(err));
            return err;
        }
    }
    err = pzem_log_de_self_test();
    if (err != ESP_OK) {
        return err;
    }
#if APP_PZEM_USE_BITBANG_UART
    err = pzem_set_transport(0, false);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "PZEM bitbang pin config failed: %s", esp_err_to_name(err));
        return err;
    }
#else
    APP_LOG_ON_ERROR(uart_set_mode(APP_PZEM_UART_PORT, UART_MODE_UART));
    APP_LOG_ON_ERROR(uart_set_line_inverse(APP_PZEM_UART_PORT, 0));
#endif
    APP_LOG_ON_ERROR(pzem_set_direction(1, false));

    ESP_LOGI(TAG, "PZEM %s/RS485 ready: port=%d TX=%d RX=%d EN=%d ALT=%d baud=%d profile=8N1 modbus_addr=0x%02X",
             APP_PZEM_USE_BITBANG_UART ? "bitbang" : "UART",
             APP_PZEM_UART_PORT, APP_PZEM_TX_GPIO, APP_PZEM_RX_GPIO,
             APP_PZEM_RS485_DE_RE_GPIO, APP_PZEM_RS485_DE_RE_ALT_GPIO,
             APP_PZEM_BAUD_RATE, APP_PZEM_MODBUS_ADDR);
    s_initialized = true;
    return ESP_OK;
}

static void pzem_log_partial_response(const char *transport_name,
                                      const char *direction_name,
                                      uint8_t addr,
                                      const uint8_t *response, int got, size_t expected)
{
    char hex[64];
    if (got <= 0) {
        snprintf(hex, sizeof(hex), "none");
    } else {
        pzem_format_hex(response, (size_t)got, hex, sizeof(hex));
    }

    ESP_LOGW(TAG, "PZEM %s %s addr=0x%02X response timeout got=%d expected=%u bytes=%s",
             transport_name, direction_name, addr, got, (unsigned)expected, hex);
}

static esp_err_t pzem_modbus_read_addr(size_t transport_index,
                                       size_t direction_index,
                                       size_t uart_profile_index,
                                       uint8_t addr, uint8_t func,
                                       uint16_t reg, uint16_t count,
                                       uint16_t *registers, size_t register_capacity,
                                       uint32_t timeout_ms)
{
    if (registers == NULL || register_capacity < count) {
        return ESP_ERR_INVALID_ARG;
    }
    if (transport_index >= PZEM_TRANSPORT_COUNT ||
        uart_profile_index >= PZEM_UART_PROFILE_COUNT ||
        direction_index >= PZEM_DIRECTION_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    const pzem_transport_t *transport = &s_transports[transport_index];
    const pzem_direction_t *direction = &s_directions[direction_index];
    const pzem_uart_profile_t *uart_profile = &s_uart_profiles[uart_profile_index];

    uint8_t request[8] = {
        addr,
        func,
        (uint8_t)(reg >> 8),
        (uint8_t)(reg & 0xFF),
        (uint8_t)(count >> 8),
        (uint8_t)(count & 0xFF),
        0,
        0,
    };
    uint16_t crc = modbus_crc16(request, 6);
    request[6] = (uint8_t)(crc & 0xFF);
    request[7] = (uint8_t)(crc >> 8);

    uint8_t response[PZEM_RX_BUFFER_SIZE] = {0};
    size_t expected = 5 + ((size_t)count * 2);
    if (expected > sizeof(response)) {
        return ESP_ERR_INVALID_SIZE;
    }
    pzem_diag_set_attempt(transport, direction, uart_profile->name,
                          addr, func, reg, count, expected);

    char request_hex[64];
    pzem_format_hex(request, sizeof(request), request_hex, sizeof(request_hex));
    ESP_LOGI(TAG, "PZEM BEGIN uart=%s dir=%s addr=0x%02X func=0x%02X reg=0x%04X count=%u expect=%u",
             uart_profile->name, direction->name, addr, func, reg, count, (unsigned)expected);
    ESP_LOGI(TAG, "PZEM PINS before TX=%d RX=%d DE=%d ALT=%d frame=%s",
             safe_gpio_level(transport->tx_gpio), safe_gpio_level(transport->rx_gpio),
             pzem_primary_de_level(), pzem_alt_de_level(), request_hex);

    ESP_RETURN_ON_ERROR(pzem_set_transport(transport_index, direction->native_rs485), TAG,
                        "PZEM set transport failed");
#if APP_PZEM_USE_BITBANG_UART
    ESP_RETURN_ON_ERROR(pzem_set_direction(direction_index, true), TAG,
                        "PZEM TX direction failed");
    esp_rom_delay_us(100);
    ESP_LOGI(TAG, "PZEM STEP tx-enable TX=%d RX=%d DE=%d ALT=%d",
             safe_gpio_level(transport->tx_gpio), safe_gpio_level(transport->rx_gpio),
             pzem_primary_de_level(), pzem_alt_de_level());
    pzem_bitbang_write(transport->tx_gpio, request, sizeof(request));
    ESP_LOGI(TAG, "PZEM STEP tx-done TX=%d RX=%d DE=%d ALT=%d",
             safe_gpio_level(transport->tx_gpio), safe_gpio_level(transport->rx_gpio),
             pzem_primary_de_level(), pzem_alt_de_level());
    esp_rom_delay_us(100);
    ESP_RETURN_ON_ERROR(pzem_set_direction(direction_index, false), TAG,
                        "PZEM RX direction failed");
    s_diag.rx_idle_level = gpio_get_level(transport->rx_gpio);
    ESP_LOGI(TAG, "PZEM STEP rx-enable idle=%d TX=%d RX=%d DE=%d ALT=%d",
             s_diag.rx_idle_level, safe_gpio_level(transport->tx_gpio),
             safe_gpio_level(transport->rx_gpio), pzem_primary_de_level(),
             pzem_alt_de_level());
    bool rx_low_seen = false;
    int got = pzem_bitbang_read(transport->rx_gpio, response, expected,
                                timeout_ms, &rx_low_seen);
    s_diag.rx_low_seen = rx_low_seen;
#else
    size_t buffered = 0;
    ESP_RETURN_ON_ERROR(pzem_set_uart_profile(uart_profile_index), TAG,
                        "PZEM UART profile failed");
    ESP_RETURN_ON_ERROR(uart_set_line_inverse(APP_PZEM_UART_PORT, direction->inverse_mask),
                        TAG, "PZEM UART inverse config failed");
    ESP_RETURN_ON_ERROR(uart_set_mode(APP_PZEM_UART_PORT,
                                      direction->native_rs485 ?
                                      UART_MODE_RS485_HALF_DUPLEX : UART_MODE_UART),
                        TAG, "PZEM UART mode config failed");
    uart_flush_input(APP_PZEM_UART_PORT);
    (void)uart_get_buffered_data_len(APP_PZEM_UART_PORT, &buffered);
    ESP_LOGI(TAG, "PZEM STEP uart-ready buffered=%u TX=%d RX=%d DE=%d ALT=%d",
             (unsigned)buffered, safe_gpio_level(transport->tx_gpio),
             safe_gpio_level(transport->rx_gpio), pzem_primary_de_level(),
             pzem_alt_de_level());
    if (!direction->native_rs485) {
        ESP_RETURN_ON_ERROR(pzem_set_direction(direction_index, true), TAG,
                            "PZEM TX direction failed");
        esp_rom_delay_us(100);
    }
    ESP_LOGI(TAG, "PZEM STEP tx-enable TX=%d RX=%d DE=%d ALT=%d",
             safe_gpio_level(transport->tx_gpio), safe_gpio_level(transport->rx_gpio),
             pzem_primary_de_level(), pzem_alt_de_level());
    int written = uart_write_bytes(APP_PZEM_UART_PORT, request, sizeof(request));
    ESP_RETURN_ON_FALSE(written == sizeof(request), ESP_FAIL, TAG,
                        "PZEM UART write failed");
    ESP_RETURN_ON_ERROR(uart_wait_tx_done(APP_PZEM_UART_PORT,
                                          pdMS_TO_TICKS(PZEM_TX_DONE_TIMEOUT_MS)),
                        TAG, "PZEM UART TX timeout");
    ESP_LOGI(TAG, "PZEM STEP tx-done written=%d TX=%d RX=%d DE=%d ALT=%d",
             written, safe_gpio_level(transport->tx_gpio), safe_gpio_level(transport->rx_gpio),
             pzem_primary_de_level(), pzem_alt_de_level());
    if (!direction->native_rs485) {
        esp_rom_delay_us(100);
        ESP_RETURN_ON_ERROR(pzem_set_direction(direction_index, false), TAG,
                            "PZEM RX direction failed");
    }
    s_diag.rx_idle_level = gpio_get_level(transport->rx_gpio);
    (void)uart_get_buffered_data_len(APP_PZEM_UART_PORT, &buffered);
    ESP_LOGI(TAG, "PZEM STEP rx-enable idle=%d buffered=%u TX=%d RX=%d DE=%d ALT=%d",
             s_diag.rx_idle_level, (unsigned)buffered,
             safe_gpio_level(transport->tx_gpio), safe_gpio_level(transport->rx_gpio),
             pzem_primary_de_level(), pzem_alt_de_level());

    int got = uart_read_bytes(APP_PZEM_UART_PORT, response, sizeof(response),
                              pdMS_TO_TICKS(timeout_ms));
    s_diag.rx_low_seen = got > 0;
    (void)uart_get_buffered_data_len(APP_PZEM_UART_PORT, &buffered);
    ESP_LOGI(TAG, "PZEM STEP rx-done got=%d remain=%u idle=%d TX=%d RX=%d DE=%d ALT=%d",
             got, (unsigned)buffered, safe_gpio_level(transport->rx_gpio),
             safe_gpio_level(transport->tx_gpio), safe_gpio_level(transport->rx_gpio),
             pzem_primary_de_level(), pzem_alt_de_level());
#endif
    pzem_log_raw_bytes("PZEM RXRAW", response, got);

    for (int offset = 0; offset + (int)expected <= got; offset++) {
        const uint8_t *frame = &response[offset];
        if (frame[0] != addr || frame[1] != func || frame[2] != count * 2) {
            ESP_LOGI(TAG, "PZEM SCAN skip off=%d head=%02X %02X %02X",
                     offset, frame[0], frame[1], frame[2]);
            continue;
        }

        uint16_t got_crc = (uint16_t)frame[expected - 2] |
                           ((uint16_t)frame[expected - 1] << 8);
        uint16_t calc_crc = modbus_crc16(frame, expected - 2);
        if (got_crc != calc_crc) {
            pzem_diag_set_response(frame, (int)expected, expected, ESP_ERR_INVALID_CRC);
            ESP_LOGW(TAG, "PZEM CRC mismatch offset=%d got=0x%04X calc=0x%04X",
                     offset, got_crc, calc_crc);
            return ESP_ERR_INVALID_CRC;
        }

        for (uint16_t i = 0; i < count; i++) {
            registers[i] = read_be16(&frame[3 + i * 2]);
        }
        pzem_diag_set_response(frame, (int)expected, expected, ESP_OK);
        s_diag.online = true;
        pzem_log_raw_bytes("PZEM VALID", frame, (int)expected);
        if (offset > 0) {
            ESP_LOGW(TAG, "PZEM valid frame after %d leading byte(s)", offset);
        }
        return ESP_OK;
    }

    if (got >= 5) {
        for (int offset = 0; offset + 5 <= got; offset++) {
            const uint8_t *frame = &response[offset];
            if (frame[0] != addr || frame[1] != (uint8_t)(func | 0x80)) {
                continue;
            }
            uint16_t got_crc = (uint16_t)frame[3] | ((uint16_t)frame[4] << 8);
            uint16_t calc_crc = modbus_crc16(frame, 3);
            if (got_crc == calc_crc) {
                pzem_diag_set_response(frame, 5, expected, ESP_ERR_INVALID_RESPONSE);
                pzem_log_raw_bytes("PZEM EXCEPTION", frame, 5);
                ESP_LOGW(TAG, "PZEM exception addr=0x%02X func=0x%02X code=0x%02X",
                         frame[0], frame[1], frame[2]);
                return ESP_ERR_INVALID_RESPONSE;
            }
        }
    }

    if (got < (int)expected) {
        pzem_diag_set_response(response, got, expected, ESP_ERR_TIMEOUT);
        pzem_log_partial_response(transport->name, direction->name, addr,
                                  response, got, expected);
        return ESP_ERR_TIMEOUT;
    }

    pzem_diag_set_response(response, got, expected, ESP_ERR_INVALID_RESPONSE);
    ESP_LOGW(TAG, "PZEM no valid frame in %d byte(s)", got);
    return ESP_ERR_INVALID_RESPONSE;
}

static void pzem_set_active_link(uint8_t addr, size_t uart_profile_index)
{
    s_active_addr = addr;
    s_active_transport = 0;
    s_active_direction = 1;
    s_active_uart_profile = uart_profile_index;
    ESP_LOGI(TAG, "PZEM active link: %s gpio-high-tx addr=0x%02X func=0x04 count=8",
             s_uart_profiles[uart_profile_index].name, addr);
}

static esp_err_t pzem_read_default_profile(uint8_t addr, size_t uart_profile_index,
                                           uint16_t *registers,
                                           size_t register_capacity,
                                           uint32_t timeout_ms)
{
    ESP_LOGI(TAG, "PZEM default poll %s gpio-high-tx addr=0x%02X func=0x04 count=8",
             s_uart_profiles[uart_profile_index].name, addr);
    esp_err_t err = pzem_modbus_read_addr(0, 1, uart_profile_index,
                                          addr, 0x04, PZEM_INPUT_REG_BASE, PZEM_DC_REG_COUNT,
                                          registers, register_capacity,
                                          timeout_ms);
    if (err == ESP_OK) {
        pzem_set_active_link(addr, uart_profile_index);
    }
    return err;
}

static esp_err_t pzem_scan_addresses(uint16_t *registers, size_t register_capacity)
{
    ESP_LOGW(TAG, "PZEM address scan start: 9600 8N1 func=0x04 count=8 dir=gpio-high-tx range=0x01..0x0A");
    for (uint16_t addr = 1; addr <= PZEM_SCAN_ADDR_MAX; addr++) {
        ESP_LOGI(TAG, "PZEM scan addr=0x%02X", (unsigned)addr);
        esp_err_t err = pzem_read_default_profile((uint8_t)addr, 0, registers,
                                                  register_capacity,
                                                  PZEM_SCAN_RESPONSE_TIMEOUT_MS);
        if (err == ESP_OK) {
            ESP_LOGW(TAG, "PZEM address scan FOUND addr=0x%02X", (unsigned)addr);
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(300));
    }

    ESP_LOGW(TAG, "PZEM address scan no response on 0x01..0x0A");
    return ESP_ERR_TIMEOUT;
}

static esp_err_t pzem_modbus_read(uint16_t *registers, size_t register_capacity)
{
    uint8_t candidates[] = {
        s_active_addr != 0 ? s_active_addr : APP_PZEM_MODBUS_ADDR,
        APP_PZEM_MODBUS_ADDR,
        0x01,
    };
    esp_err_t last_err = ESP_ERR_TIMEOUT;

    for (size_t i = 0; i < sizeof(candidates); i++) {
        uint8_t addr = candidates[i];
        if (addr == 0) {
            continue;
        }
        bool duplicate_addr = false;
        for (size_t j = 0; j < i; j++) {
            if (candidates[j] == addr) {
                duplicate_addr = true;
                break;
            }
        }
        if (duplicate_addr) {
            continue;
        }

        last_err = pzem_read_default_profile(addr, 0, registers, register_capacity,
                                             PZEM_RESPONSE_TIMEOUT_MS);
        if (last_err == ESP_OK) {
            return ESP_OK;
        }

    }

    last_err = pzem_scan_addresses(registers, register_capacity);
    return last_err;
}

esp_err_t pzem_meter_read(app_external_power_state_t *state)
{
    if (state == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *state = (app_external_power_state_t){0};

    esp_err_t err = pzem_meter_init();
    if (err != ESP_OK) {
        return err;
    }

    uint16_t dc_reg[PZEM_DC_REG_COUNT] = {0};
    err = pzem_modbus_read(dc_reg, PZEM_DC_REG_COUNT);
    if (err == ESP_OK) {
        if (s_diag.last_count < PZEM_DC_REG_PARSE_MIN) {
            ESP_LOGW(TAG, "PZEM response has too few registers: %u", s_diag.last_count);
            return ESP_ERR_INVALID_SIZE;
        }
        uint32_t dc_power_deci_w = ((uint32_t)dc_reg[3] << 16) | dc_reg[2];
        uint32_t dc_energy_wh = ((uint32_t)dc_reg[5] << 16) | dc_reg[4];
        state->voltage_v = dc_reg[0] / 100.0f;
        state->current_a = dc_reg[1] / 100.0f;
        state->power_w = dc_power_deci_w / 10.0f;
        state->energy_kwh = dc_energy_wh / 1000.0f;
        state->frequency_hz = 0.0f;
        state->power_factor = 0.0f;
        state->online = true;

        ESP_LOGI(TAG, "PZEM DC %.2fV %.2fA %.1fW %.3fkWh",
                 state->voltage_v, state->current_a, state->power_w,
                 state->energy_kwh);
        return ESP_OK;
    }

    ESP_LOGW(TAG, "PZEM read failed: %s", esp_err_to_name(err));
    return err;
}
