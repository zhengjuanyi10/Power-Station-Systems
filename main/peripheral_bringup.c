/*
 * Peripheral bring-up helpers.
 *
 * MAX98357 has no readable ID pin, so the audio test confirms that the ESP32
 * I2S transmitter can drive BCLK/LRCLK/DIN and sends a short square-wave tone.
 * The servo reset holds the configured tracker servos at center long enough for
 * mechanical reset, then releases PWM.
 */

#include "peripheral_bringup.h"

#include "app_config.h"
#include "app_log.h"

#include <stdint.h>

#include "driver/gpio.h"
#include "driver/i2s_std.h"
#include "driver/ledc.h"
#include "esp_check.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "peripheral_bringup";

#define AUDIO_SAMPLE_RATE_HZ 16000
#define AUDIO_TEST_FREQ_HZ 880
#define AUDIO_TEST_AMPLITUDE 3000
#define AUDIO_TEST_CHUNK_SAMPLES 128
#define AUDIO_TEST_CHUNKS 25

#define SERVO_FREQ_HZ 50
#define SERVO_PERIOD_US 20000
#define SERVO_CENTER_US 1500
#define SERVO_RESET_HOLD_MS 2500
#define SERVO_DUTY_RES LEDC_TIMER_14_BIT
#define SERVO_DUTY_MAX ((1U << 14) - 1U)

static uint32_t servo_pulse_to_duty(uint32_t pulse_us)
{
    return (pulse_us * SERVO_DUTY_MAX + SERVO_PERIOD_US / 2) / SERVO_PERIOD_US;
}

static esp_err_t servo_reset_channel(gpio_num_t gpio, ledc_channel_t channel)
{
    gpio_reset_pin(gpio);
    ledc_channel_config_t config = {
        .gpio_num = gpio,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = channel,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = LEDC_TIMER_0,
        .duty = servo_pulse_to_duty(SERVO_CENTER_US),
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&config), TAG,
                        "servo GPIO%d channel config failed", gpio);
    ESP_RETURN_ON_ERROR(ledc_update_duty(LEDC_LOW_SPEED_MODE, channel), TAG,
                        "servo GPIO%d duty update failed", gpio);
    return ESP_OK;
}

static esp_err_t servo_reset_pair(void)
{
    ledc_timer_config_t timer = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = SERVO_DUTY_RES,
        .timer_num = LEDC_TIMER_0,
        .freq_hz = SERVO_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer), TAG, "servo timer config failed");

    ESP_RETURN_ON_ERROR(servo_reset_channel(APP_SERVO_1_GPIO, LEDC_CHANNEL_0),
                        TAG, "servo1 reset failed");
    ESP_RETURN_ON_ERROR(servo_reset_channel(APP_SERVO_2_GPIO, LEDC_CHANNEL_1),
                        TAG, "servo2 reset failed");
    ESP_LOGI(TAG, "Servo reset pulse active: GPIO%d GPIO%d center=%dus hold=%dms",
             APP_SERVO_1_GPIO, APP_SERVO_2_GPIO, SERVO_CENTER_US, SERVO_RESET_HOLD_MS);

    vTaskDelay(pdMS_TO_TICKS(SERVO_RESET_HOLD_MS));
    APP_LOG_ON_ERROR(ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_0, 0));
    APP_LOG_ON_ERROR(ledc_stop(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, 0));
    gpio_set_direction(APP_SERVO_1_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_direction(APP_SERVO_2_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(APP_SERVO_1_GPIO, 0);
    gpio_set_level(APP_SERVO_2_GPIO, 0);
    ESP_LOGI(TAG, "Servo reset done; signal lines held low until tracking is enabled");
    return ESP_OK;
}

static void fill_audio_test_chunk(int16_t *samples, size_t sample_count, int *phase)
{
    const int half_period = AUDIO_SAMPLE_RATE_HZ / (AUDIO_TEST_FREQ_HZ * 2);
    for (size_t i = 0; i < sample_count; i++) {
        samples[i] = (*phase / half_period) % 2 == 0 ?
                     AUDIO_TEST_AMPLITUDE : -AUDIO_TEST_AMPLITUDE;
        *phase = (*phase + 1) % (half_period * 2);
    }
}

static esp_err_t audio_max98357_test(void)
{
    i2s_chan_handle_t tx = NULL;
    i2s_chan_config_t chan_cfg = I2S_CHANNEL_DEFAULT_CONFIG(I2S_NUM_0, I2S_ROLE_MASTER);
    ESP_RETURN_ON_ERROR(i2s_new_channel(&chan_cfg, &tx, NULL), TAG,
                        "I2S channel create failed");

    i2s_std_config_t std_cfg = {
        .clk_cfg = I2S_STD_CLK_DEFAULT_CONFIG(AUDIO_SAMPLE_RATE_HZ),
        .slot_cfg = I2S_STD_PHILIPS_SLOT_DEFAULT_CONFIG(I2S_DATA_BIT_WIDTH_16BIT,
                                                        I2S_SLOT_MODE_MONO),
        .gpio_cfg = {
            .mclk = I2S_GPIO_UNUSED,
            .bclk = APP_MAX98357_BCLK_GPIO,
            .ws = APP_MAX98357_LRC_GPIO,
            .dout = APP_MAX98357_DIN_GPIO,
            .din = I2S_GPIO_UNUSED,
            .invert_flags = {
                .mclk_inv = false,
                .bclk_inv = false,
                .ws_inv = false,
            },
        },
    };

    esp_err_t err = i2s_channel_init_std_mode(tx, &std_cfg);
    if (err == ESP_OK) {
        err = i2s_channel_enable(tx);
    }

    int phase = 0;
    int16_t chunk[AUDIO_TEST_CHUNK_SAMPLES];
    for (int c = 0; err == ESP_OK && c < AUDIO_TEST_CHUNKS; c++) {
        fill_audio_test_chunk(chunk, AUDIO_TEST_CHUNK_SAMPLES, &phase);
        size_t written = 0;
        err = i2s_channel_write(tx, chunk, sizeof(chunk), &written, 100);
        if (err == ESP_OK && written != sizeof(chunk)) {
            err = ESP_ERR_TIMEOUT;
        }
    }

    if (tx != NULL) {
        APP_LOG_ON_ERROR(i2s_channel_disable(tx));
        APP_LOG_ON_ERROR(i2s_del_channel(tx));
    }

    if (err == ESP_OK) {
        ESP_LOGI(TAG, "MAX98357 I2S test tone sent: BCLK=%d LRCLK=%d DIN=%d",
                 APP_MAX98357_BCLK_GPIO, APP_MAX98357_LRC_GPIO, APP_MAX98357_DIN_GPIO);
    } else {
        ESP_LOGW(TAG, "MAX98357 I2S test failed: %s", esp_err_to_name(err));
    }
    return err;
}

static void peripheral_bringup_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(600));
    APP_LOG_ON_ERROR(servo_reset_pair());
    APP_LOG_ON_ERROR(audio_max98357_test());
    vTaskDelete(NULL);
}

esp_err_t peripheral_bringup_start(void)
{
    BaseType_t ok = xTaskCreate(peripheral_bringup_task, "periph_bringup",
                                4096, NULL, 3, NULL);
    return ok == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
