/*
 * ILI9488 raw SPI drawing helpers.
 *
 * Keeps the low-level display bus, panel initialization, primitive drawing,
 * and tiny ASCII renderer out of the higher-level page state machine.
 */

#include "display_lcd.h"

#include "app_config.h"
#include "app_log.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#include "driver/gpio.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "display_lcd";

#define LCD_HOST APP_LCD_SPI_HOST
#define LCD_DRAW_ROWS 16
#define LCD_TEXT_FLUSH_ROWS 8

typedef struct {
    uint8_t cmd;
    uint8_t data[16];
    uint8_t len;
} lcd_init_cmd_t;

static spi_device_handle_t s_lcd_spi;

static void lcd_cs(int level)
{
    gpio_set_level(APP_LCD_CS_GPIO, level);
}

static void lcd_dc(int level)
{
    gpio_set_level(APP_LCD_DC_GPIO, level);
}

static esp_err_t lcd_spi_write(const void *data, size_t len)
{
    if (len == 0) {
        return ESP_OK;
    }

    spi_transaction_t trans = {
        .length = len * 8,
        .tx_buffer = data,
    };

    return spi_device_polling_transmit(s_lcd_spi, &trans);
}

static esp_err_t lcd_write_cmd(uint8_t cmd)
{
    lcd_dc(0);
    lcd_cs(0);
    esp_err_t err = lcd_spi_write(&cmd, 1);
    lcd_cs(1);
    return err;
}

static esp_err_t lcd_write_data(const void *data, size_t len)
{
    lcd_dc(1);
    lcd_cs(0);
    esp_err_t err = lcd_spi_write(data, len);
    lcd_cs(1);
    return err;
}

static esp_err_t lcd_write_cmd_data(uint8_t cmd, const void *data, size_t len)
{
    ESP_RETURN_ON_ERROR(lcd_write_cmd(cmd), TAG, "LCD cmd 0x%02X failed", cmd);
    ESP_RETURN_ON_ERROR(lcd_write_data(data, len), TAG, "LCD data 0x%02X failed", cmd);
    return ESP_OK;
}

static void lcd_hardware_reset(void)
{
    gpio_set_level(APP_LCD_RST_GPIO, 0);
    vTaskDelay(pdMS_TO_TICKS(50));
    gpio_set_level(APP_LCD_RST_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(120));
}

static esp_err_t lcd_set_window(int x0, int y0, int x1, int y1)
{
    uint8_t col[] = {
        (uint8_t)(x0 >> 8), (uint8_t)(x0 & 0xff),
        (uint8_t)(x1 >> 8), (uint8_t)(x1 & 0xff),
    };
    uint8_t row[] = {
        (uint8_t)(y0 >> 8), (uint8_t)(y0 & 0xff),
        (uint8_t)(y1 >> 8), (uint8_t)(y1 & 0xff),
    };

    ESP_RETURN_ON_ERROR(lcd_write_cmd_data(0x2A, col, sizeof(col)), TAG, "CASET failed");
    ESP_RETURN_ON_ERROR(lcd_write_cmd_data(0x2B, row, sizeof(row)), TAG, "PASET failed");
    ESP_RETURN_ON_ERROR(lcd_write_cmd(0x2C), TAG, "RAMWR failed");
    return ESP_OK;
}

esp_err_t lcd_fill_rect(int x, int y, int width, int height,
                        uint8_t r, uint8_t g, uint8_t b)
{
    const size_t max_pixels = width * LCD_DRAW_ROWS;
    uint8_t *buffer = heap_caps_malloc(max_pixels * 3, MALLOC_CAP_DMA);
    if (buffer == NULL) {
        return ESP_ERR_NO_MEM;
    }

    for (size_t i = 0; i < max_pixels; i++) {
        buffer[i * 3 + 0] = r;
        buffer[i * 3 + 1] = g;
        buffer[i * 3 + 2] = b;
    }

    for (int row = y; row < y + height; row += LCD_DRAW_ROWS) {
        int rows = LCD_DRAW_ROWS;
        if (row + rows > y + height) {
            rows = y + height - row;
        }

        ESP_RETURN_ON_ERROR(lcd_set_window(x, row, x + width - 1, row + rows - 1),
                            TAG, "set window failed");
        ESP_RETURN_ON_ERROR(lcd_write_data(buffer, width * rows * 3), TAG, "draw failed");
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    free(buffer);
    return ESP_OK;
}

esp_err_t lcd_fill_screen(uint8_t r, uint8_t g, uint8_t b)
{
    return lcd_fill_rect(0, 0, APP_LCD_HRES, APP_LCD_VRES, r, g, b);
}

esp_err_t lcd_draw_box(int x, int y, int width, int height,
                       uint8_t r, uint8_t g, uint8_t b)
{
    ESP_RETURN_ON_ERROR(lcd_fill_rect(x, y, width, 2, r, g, b), TAG, "box top failed");
    ESP_RETURN_ON_ERROR(lcd_fill_rect(x, y + height - 2, width, 2, r, g, b),
                        TAG, "box bottom failed");
    ESP_RETURN_ON_ERROR(lcd_fill_rect(x, y, 2, height, r, g, b), TAG, "box left failed");
    ESP_RETURN_ON_ERROR(lcd_fill_rect(x + width - 2, y, 2, height, r, g, b),
                        TAG, "box right failed");
    return ESP_OK;
}

static uint8_t font5x7_row(char ch, int row)
{
    static const uint8_t blank[7] = {0, 0, 0, 0, 0, 0, 0};
    static const uint8_t glyph_0[7] = {0x0e, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0e};
    static const uint8_t glyph_1[7] = {0x04, 0x0c, 0x04, 0x04, 0x04, 0x04, 0x0e};
    static const uint8_t glyph_2[7] = {0x0e, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1f};
    static const uint8_t glyph_3[7] = {0x1e, 0x01, 0x01, 0x0e, 0x01, 0x01, 0x1e};
    static const uint8_t glyph_4[7] = {0x02, 0x06, 0x0a, 0x12, 0x1f, 0x02, 0x02};
    static const uint8_t glyph_5[7] = {0x1f, 0x10, 0x10, 0x1e, 0x01, 0x01, 0x1e};
    static const uint8_t glyph_6[7] = {0x0e, 0x10, 0x10, 0x1e, 0x11, 0x11, 0x0e};
    static const uint8_t glyph_7[7] = {0x1f, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08};
    static const uint8_t glyph_8[7] = {0x0e, 0x11, 0x11, 0x0e, 0x11, 0x11, 0x0e};
    static const uint8_t glyph_9[7] = {0x0e, 0x11, 0x11, 0x0f, 0x01, 0x01, 0x0e};
    static const uint8_t glyph_a[7] = {0x0e, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11};
    static const uint8_t glyph_c[7] = {0x0f, 0x10, 0x10, 0x10, 0x10, 0x10, 0x0f};
    static const uint8_t glyph_d[7] = {0x1e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1e};
    static const uint8_t glyph_e[7] = {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x1f};
    static const uint8_t glyph_f[7] = {0x1f, 0x10, 0x10, 0x1e, 0x10, 0x10, 0x10};
    static const uint8_t glyph_g[7] = {0x0f, 0x10, 0x10, 0x13, 0x11, 0x11, 0x0f};
    static const uint8_t glyph_h[7] = {0x11, 0x11, 0x11, 0x1f, 0x11, 0x11, 0x11};
    static const uint8_t glyph_i[7] = {0x0e, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0e};
    static const uint8_t glyph_l[7] = {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1f};
    static const uint8_t glyph_m[7] = {0x11, 0x1b, 0x15, 0x15, 0x11, 0x11, 0x11};
    static const uint8_t glyph_n[7] = {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11};
    static const uint8_t glyph_o[7] = {0x0e, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e};
    static const uint8_t glyph_p[7] = {0x1e, 0x11, 0x11, 0x1e, 0x10, 0x10, 0x10};
    static const uint8_t glyph_q[7] = {0x0e, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0d};
    static const uint8_t glyph_r[7] = {0x1e, 0x11, 0x11, 0x1e, 0x14, 0x12, 0x11};
    static const uint8_t glyph_s[7] = {0x0f, 0x10, 0x10, 0x0e, 0x01, 0x01, 0x1e};
    static const uint8_t glyph_t[7] = {0x1f, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04};
    static const uint8_t glyph_u[7] = {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0e};
    static const uint8_t glyph_v[7] = {0x11, 0x11, 0x11, 0x11, 0x0a, 0x0a, 0x04};
    static const uint8_t glyph_w[7] = {0x11, 0x11, 0x11, 0x15, 0x15, 0x1b, 0x11};
    static const uint8_t glyph_x[7] = {0x11, 0x0a, 0x04, 0x04, 0x04, 0x0a, 0x11};
    static const uint8_t glyph_y[7] = {0x11, 0x11, 0x0a, 0x04, 0x04, 0x04, 0x04};
    static const uint8_t glyph_z[7] = {0x1f, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1f};
    static const uint8_t glyph_colon[7] = {0x00, 0x04, 0x04, 0x00, 0x04, 0x04, 0x00};
    static const uint8_t glyph_dot[7] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x0c, 0x0c};
    static const uint8_t glyph_dash[7] = {0x00, 0x00, 0x00, 0x1f, 0x00, 0x00, 0x00};
    static const uint8_t glyph_slash[7] = {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10};

    const uint8_t *glyph = blank;
    switch (ch) {
    case '0': glyph = glyph_0; break;
    case '1': glyph = glyph_1; break;
    case '2': glyph = glyph_2; break;
    case '3': glyph = glyph_3; break;
    case '4': glyph = glyph_4; break;
    case '5': glyph = glyph_5; break;
    case '6': glyph = glyph_6; break;
    case '7': glyph = glyph_7; break;
    case '8': glyph = glyph_8; break;
    case '9': glyph = glyph_9; break;
    case 'A': glyph = glyph_a; break;
    case 'C': glyph = glyph_c; break;
    case 'D': glyph = glyph_d; break;
    case 'E': glyph = glyph_e; break;
    case 'F': glyph = glyph_f; break;
    case 'G': glyph = glyph_g; break;
    case 'H': glyph = glyph_h; break;
    case 'I': glyph = glyph_i; break;
    case 'L': glyph = glyph_l; break;
    case 'M': glyph = glyph_m; break;
    case 'N': glyph = glyph_n; break;
    case 'O': glyph = glyph_o; break;
    case 'P': glyph = glyph_p; break;
    case 'Q': glyph = glyph_q; break;
    case 'R': glyph = glyph_r; break;
    case 'S': glyph = glyph_s; break;
    case 'T': glyph = glyph_t; break;
    case 'U': glyph = glyph_u; break;
    case 'V': glyph = glyph_v; break;
    case 'W': glyph = glyph_w; break;
    case 'X': glyph = glyph_x; break;
    case 'Y': glyph = glyph_y; break;
    case 'Z': glyph = glyph_z; break;
    case ':': glyph = glyph_colon; break;
    case '.': glyph = glyph_dot; break;
    case '-': glyph = glyph_dash; break;
    case '/': glyph = glyph_slash; break;
    default: break;
    }

    return glyph[row];
}

static void lcd_text_buffer_pixel(uint8_t *buffer, int width, int height,
                                  int x, int y, uint8_t r, uint8_t g, uint8_t b)
{
    if (x < 0 || y < 0 || x >= width || y >= height) {
        return;
    }

    size_t index = ((size_t)y * width + x) * 3;
    buffer[index + 0] = r;
    buffer[index + 1] = g;
    buffer[index + 2] = b;
}

static void lcd_draw_char_to_buffer(uint8_t *buffer, int width, int height, int x,
                                    int y, char ch, int scale,
                                    uint8_t r, uint8_t g, uint8_t b)
{
    for (int row = 0; row < 7; row++) {
        uint8_t bits = font5x7_row(ch, row);
        for (int col = 0; col < 5; col++) {
            if ((bits & (1 << (4 - col))) == 0) {
                continue;
            }

            for (int dy = 0; dy < scale; dy++) {
                for (int dx = 0; dx < scale; dx++) {
                    lcd_text_buffer_pixel(buffer, width, height, x + col * scale + dx,
                                          y + row * scale + dy, r, g, b);
                }
            }
        }
    }
}

static int lcd_text_width(const char *text, int scale)
{
    return (int)strlen(text) * 6 * scale + 4;
}

void lcd_draw_text_at(int x, int y, const char *text, int scale,
                      uint8_t r, uint8_t g, uint8_t b)
{
    lcd_cs(1);

    int width = lcd_text_width(text, scale);
    int height = 7 * scale + 8;
    if (x < 0 || y < 0 || x >= APP_LCD_HRES || y >= APP_LCD_VRES) {
        return;
    }
    if (x + width > APP_LCD_HRES) {
        width = APP_LCD_HRES - x;
    }
    if (y + height > APP_LCD_VRES) {
        height = APP_LCD_VRES - y;
    }
    if (width <= 0 || height <= 0) {
        return;
    }

    uint8_t *buffer = heap_caps_calloc((size_t)width * height, 3, MALLOC_CAP_DMA);
    if (buffer == NULL) {
        ESP_LOGE(TAG, "text buffer alloc failed");
        return;
    }

    int cursor_x = 2;
    while (*text != '\0' && cursor_x < width - 6 * scale) {
        char ch = *text++;
        if (ch >= 'a' && ch <= 'z') {
            ch = (char)(ch - 'a' + 'A');
        }
        lcd_draw_char_to_buffer(buffer, width, height, cursor_x, 3, ch, scale, r, g, b);
        cursor_x += 6 * scale;
    }

    for (int row = 0; row < height; row += LCD_TEXT_FLUSH_ROWS) {
        int rows = LCD_TEXT_FLUSH_ROWS;
        if (row + rows > height) {
            rows = height - row;
        }

        APP_LOG_ON_ERROR(lcd_set_window(x, y + row, x + width - 1, y + row + rows - 1));
        APP_LOG_ON_ERROR(lcd_write_data(&buffer[(size_t)row * width * 3],
                                       (size_t)width * rows * 3));
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    free(buffer);
}

void lcd_draw_text_centered(int x, int y, int width, const char *text,
                            int scale, uint8_t r, uint8_t g, uint8_t b)
{
    int text_width = lcd_text_width(text, scale);
    int text_x = x + (width - text_width) / 2;
    if (text_x < x + 4) {
        text_x = x + 4;
    }
    lcd_draw_text_at(text_x, y, text, scale, r, g, b);
}

void lcd_set_backlight(bool on)
{
#if APP_LCD_BL_ALWAYS_ON
    (void)on;
    return;
#else
    if (APP_LCD_BL_GPIO == GPIO_NUM_NC) {
        (void)on;
        return;
    }
    int active_level = APP_LCD_BL_ACTIVE_LEVEL ? 1 : 0;
    gpio_set_level(APP_LCD_BL_GPIO, on ? active_level : 1 - active_level);
#endif
}

static esp_err_t lcd_init_spi_bus(void)
{
    uint64_t control_pin_mask = (1ULL << APP_LCD_CS_GPIO) |
                                (1ULL << APP_LCD_DC_GPIO) |
                                (1ULL << APP_LCD_RST_GPIO);
    if (APP_LCD_BL_GPIO != GPIO_NUM_NC) {
        control_pin_mask |= 1ULL << APP_LCD_BL_GPIO;
    }

    gpio_config_t io_conf = {
        .pin_bit_mask = control_pin_mask,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io_conf), TAG, "LCD GPIO config failed");

    lcd_cs(1);
    lcd_dc(1);
    gpio_set_level(APP_LCD_RST_GPIO, 1);
    lcd_set_backlight(true);

    spi_bus_config_t bus_config = {
        .mosi_io_num = APP_LCD_MOSI_GPIO,
        .miso_io_num = GPIO_NUM_NC,
        .sclk_io_num = APP_LCD_CLK_GPIO,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
        .max_transfer_sz = APP_LCD_HRES * LCD_DRAW_ROWS * 3,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus_config, SPI_DMA_CH_AUTO),
                        TAG, "SPI bus init failed");

    spi_device_interface_config_t lcd_dev_config = {
        .clock_speed_hz = APP_LCD_SPI_CLOCK_HZ,
        .mode = 0,
        .spics_io_num = GPIO_NUM_NC,
        .queue_size = 1,
    };
    ESP_RETURN_ON_ERROR(spi_bus_add_device(LCD_HOST, &lcd_dev_config, &s_lcd_spi),
                        TAG, "SPI LCD device add failed");

    ESP_LOGI(TAG, "LCD SPI ready: SCK=%d MOSI=%d MISO=%d CS=%d DC=%d RST=%d BL=%d pclk=%dHz",
             APP_LCD_CLK_GPIO, APP_LCD_MOSI_GPIO, GPIO_NUM_NC,
             APP_LCD_CS_GPIO,
             APP_LCD_DC_GPIO, APP_LCD_RST_GPIO, APP_LCD_BL_GPIO,
             APP_LCD_SPI_CLOCK_HZ);
    return ESP_OK;
}

static esp_err_t lcd_init_panel(void)
{
    static const lcd_init_cmd_t init_cmds[] = {
        {0xE0, {0x00, 0x03, 0x09, 0x08, 0x16, 0x0A, 0x3F, 0x78,
                0x4C, 0x09, 0x0A, 0x08, 0x16, 0x1A, 0x0F}, 15},
        {0xE1, {0x00, 0x16, 0x19, 0x03, 0x0F, 0x05, 0x32, 0x45,
                0x46, 0x04, 0x0E, 0x0D, 0x35, 0x37, 0x0F}, 15},
        {0xC0, {0x17, 0x15}, 2},
        {0xC1, {0x41}, 1},
        {0xC5, {0x00, 0x12, 0x80}, 3},
        {0x36, {0xE8}, 1},
        {0x3A, {0x66}, 1},
        {0xB0, {0x00}, 1},
        {0xB1, {0xA0}, 1},
        {0xB4, {0x02}, 1},
        {0xB6, {0x02, 0x02, 0x3B}, 3},
        {0xB7, {0xC6}, 1},
        {0xF7, {0xA9, 0x51, 0x2C, 0x02}, 4},
    };

    lcd_hardware_reset();

    ESP_RETURN_ON_ERROR(lcd_write_cmd(0x01), TAG, "SWRESET failed");
    vTaskDelay(pdMS_TO_TICKS(150));

    for (size_t i = 0; i < sizeof(init_cmds) / sizeof(init_cmds[0]); i++) {
        ESP_RETURN_ON_ERROR(lcd_write_cmd_data(init_cmds[i].cmd,
                                               init_cmds[i].data,
                                               init_cmds[i].len),
                            TAG, "init cmd 0x%02X failed", init_cmds[i].cmd);
    }

    ESP_RETURN_ON_ERROR(lcd_write_cmd(0x11), TAG, "SLPOUT failed");
    vTaskDelay(pdMS_TO_TICKS(120));
    ESP_RETURN_ON_ERROR(lcd_write_cmd(0x38), TAG, "IDMOFF failed");
    ESP_RETURN_ON_ERROR(lcd_write_cmd(0x29), TAG, "DISPON failed");
    vTaskDelay(pdMS_TO_TICKS(120));

    ESP_LOGI(TAG, "ILI9488 init sequence sent");
    return ESP_OK;
}

esp_err_t lcd_init(void)
{
    ESP_RETURN_ON_ERROR(lcd_init_spi_bus(), TAG, "LCD SPI init failed");
    ESP_RETURN_ON_ERROR(lcd_init_panel(), TAG, "LCD panel init failed");
    return ESP_OK;
}
