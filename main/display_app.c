/*
 * Local display bring-up task.
 *
 * Local UI state machine for the ILI9488 bring-up screen. Low-level LCD
 * drawing, capacitive touch sampling, and INA226 register access live in their
 * own modules so this file can stay focused on page flow.
 */

#include "display_app.h"

#include "app_config.h"
#include "app_i2c_mux.h"
#include "app_log.h"
#include "app_state.h"
#include "display_lcd.h"
#include "display_touch.h"
#include "environment_monitor.h"
#include "ina226_monitor.h"
#include "pzem_meter.h"
#include "timekeeper.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "driver/gpio.h"
#include "esp_check.h"
#include "esp_err.h"
#include "esp_log.h"
#include "esp_rom_sys.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "driver/ledc.h"

static const char *TAG = "display_app";

#define TOUCH_REFRESH_PERIOD_MS 30
#define GRAPH_SAMPLE_PERIOD_MS 10000
#define HOME_POWER_PERIOD_MS 5000
#define HOME_TIME_PERIOD_MS 1000
#define ENVIRONMENT_PERIOD_MS 3000
#define DS18B20_PERIOD_MS 5000
#define PZEM_PERIOD_MS 3000
#define BACKLIGHT_IDLE_TIMEOUT_MS (60 * 1000)
#define INTERNAL_FAN_ON_C 45.0f
#define INTERNAL_FAN_OFF_C 40.0f
#define FAN_PWM_FREQ_HZ 1000
#define FAN_PWM_RES_BITS 10
#define FAN_PWM_MAX_DUTY ((1U << FAN_PWM_RES_BITS) - 1U)
#define FAN_PWM_MODE LEDC_LOW_SPEED_MODE
#define FAN_PWM_TIMER LEDC_TIMER_1
#define FAN_PWM_CHANNEL LEDC_CHANNEL_2
#define FAN_PWM_ON_PERCENT 100
#define TRACKER_SERVO_FREQ_HZ 50
#define TRACKER_SERVO_PERIOD_US 20000
#define TRACKER_SERVO_CENTER_US 1500
/* Limit tracker travel to about +/-20 degrees around center on common 180-degree servos. */
#define TRACKER_SERVO_MIN_US 1390
#define TRACKER_SERVO_MAX_US 1610
#define TRACKER_SERVO_MAX_OFFSET_US 110
#define TRACKER_SERVO_SMOOTH_STEP_US 10
#define TRACKER_SERVO_SMOOTH_DELAY_MS 25
#define TRACKER_SERVO_CENTER_HOLD_MS 1800
#define TRACKER_SERVO_DUTY_RES LEDC_TIMER_14_BIT
#define TRACKER_SERVO_DUTY_MAX ((1U << 14) - 1U)
#define TRACKER_SERVO_TIMER LEDC_TIMER_0
#define TRACKER_SERVO17_CHANNEL LEDC_CHANNEL_0
#define TRACKER_SERVO18_CHANNEL LEDC_CHANNEL_1
#define TRACKER_ADJUST_PERIOD_MS 10000
#define TRACKER_LIGHT_DEADBAND_LUX 30.0f
#define TRACKER_LIGHT_DEADBAND_RATIO 0.04f
#define TRACKER_LIGHT_FULL_DIFF_RATIO 0.25f
#define TRACKER_LIGHT_MIN_USABLE_LUX 20.0f
#define TOGGLE_DEBOUNCE_MS 250
#define UI_ACTION_DEBOUNCE_MS 300

#define HOME_STATUS_X 8
#define HOME_STATUS_Y 8
#define HOME_STATUS_W 464
#define HOME_STATUS_H 124
#define HOME_TILE_Y 152
#define HOME_TILE_W 220
#define HOME_TILE_H 156
#define HOME_TILE_LEFT_X 12
#define HOME_TILE_RIGHT_X 248

#define TILE_MARGIN 8
#define TILE_GAP 8
#define TILE_W 228
#define TILE_H 148
#define GRID_LEFT_X TILE_MARGIN
#define GRID_RIGHT_X (TILE_MARGIN + TILE_W + TILE_GAP)
#define GRID_TOP_Y TILE_MARGIN
#define GRID_BOTTOM_Y (TILE_MARGIN + TILE_H + TILE_GAP)

#define POWER_LEFT_X 8
#define POWER_LEFT_W 384
#define POWER_TOP_Y 8
#define POWER_BOTTOM_Y 164
#define POWER_BLOCK_H 148
#define POWER_RETURN_X 400
#define POWER_RETURN_Y 8
#define POWER_RETURN_W 72
#define POWER_RETURN_H 304

#define CONTROL_LEFT_X POWER_LEFT_X
#define CONTROL_LEFT_W POWER_LEFT_W
#define CONTROL_TILE_GAP 8
#define CONTROL_TILE_W ((CONTROL_LEFT_W - CONTROL_TILE_GAP) / 2)
#define CONTROL_TILE_H POWER_BLOCK_H
#define CONTROL_LEFT_TILE_X CONTROL_LEFT_X
#define CONTROL_RIGHT_TILE_X (CONTROL_LEFT_X + CONTROL_TILE_W + CONTROL_TILE_GAP)
#define CONTROL_TOP_TILE_Y POWER_TOP_Y
#define CONTROL_BOTTOM_TILE_Y POWER_BOTTOM_Y

#define GRAPH_TITLE_Y 18
#define GRAPH_PLOT_X 32
#define GRAPH_PLOT_Y 74
#define GRAPH_PLOT_W 336
#define GRAPH_PLOT_H 184
#define GRAPH_POINTS 4320
#define INA_TARGET_COUNT 5

#define CONTROL_DIRTY_RELAY 0x01u
#define CONTROL_DIRTY_FAN 0x02u
#define CONTROL_DIRTY_TRACK 0x04u

typedef enum {
    APP_VIEW_HOME = 0,
    APP_VIEW_INA226_POWER_MENU,
    APP_VIEW_INA226_INPUT_MENU,
    APP_VIEW_INA226_OUTPUT_MENU,
    APP_VIEW_INA226_DATA,
    APP_VIEW_PZEM_DATA,
    APP_VIEW_CONTROL,
} app_view_t;

typedef enum {
    INA_GRAPH_POWER = 0,
    INA_GRAPH_VOLTAGE,
    INA_GRAPH_CURRENT,
    INA_GRAPH_SHUNT,
    INA_GRAPH_COUNT,
} ina_graph_metric_t;

typedef struct __attribute__((packed)) {
    uint16_t voltage_mv;
    int16_t current_ma;
    int16_t shunt_centi_mv;
    uint8_t valid;
} ina_history_point_t;

typedef struct {
    ina_history_point_t points[GRAPH_POINTS];
    uint16_t next;
    uint16_t count;
} ina_history_t;

typedef struct {
    const char *title;
    uint8_t r;
    uint8_t g;
    uint8_t b;
} graph_metric_style_t;

static const graph_metric_style_t s_graph_metric_styles[INA_GRAPH_COUNT] = {
    [INA_GRAPH_POWER] = {"POWER", 255, 180, 0},
    [INA_GRAPH_VOLTAGE] = {"VOLTAGE", 0, 220, 255},
    [INA_GRAPH_CURRENT] = {"CURRENT", 255, 220, 0},
    [INA_GRAPH_SHUNT] = {"SHUNT", 190, 170, 255},
};

static bool s_relay_on;
static bool s_fan_on;
static bool s_fan_manual_on;
static bool s_fan_auto_on;
static bool s_fan_pwm_ready;
static bool s_tracker_enabled;
static bool s_touch_was_pressed;
static uint32_t s_touch_press_sum_x;
static uint32_t s_touch_press_sum_y;
static uint16_t s_touch_press_count;
static bool s_ui_dirty;
static bool s_graph_dirty;
static bool s_home_left_dirty;
static uint8_t s_control_dirty_mask;
static TickType_t s_last_toggle_tick;
static TickType_t s_last_ui_action_tick;
static ina226_monitor_target_t s_selected_ina_target = INA226_TARGET_CHARGER;
static app_view_t s_view = APP_VIEW_HOME;
static ina_graph_metric_t s_graph_metric[INA_TARGET_COUNT];
static ina_history_t s_history[INA_TARGET_COUNT];
static ina226_sample_t s_latest_samples[INA_TARGET_COUNT];
static environment_sample_t s_environment_sample;
static app_external_power_state_t s_pzem_sample;
static pzem_meter_diag_t s_pzem_diag;
static bool s_internal_temp_online;
static float s_internal_temp_c;
static bool s_backlight_on;
static bool s_wake_touch_guard;
static TickType_t s_last_user_activity_tick;
static volatile bool s_pzem_dirty;
static bool s_home_right_force_redraw = true;
static char s_home_time_cache[16];
static char s_home_battery_cache[32];
static char s_home_runtime_cache[32];
static char s_home_env_cache[32];
static char s_home_lux_cache[32];
static bool s_tracker_servo_ready;
static bool s_tracker_force_adjust;
static uint32_t s_servo17_pulse_us = TRACKER_SERVO_CENTER_US;
static uint32_t s_servo18_pulse_us = TRACKER_SERVO_CENTER_US;
static int s_tracker_target_offset_us;
static TickType_t s_last_tracker_adjust_tick;
static bool s_battery_estimator_ready;
static float s_battery_estimated_wh;
static TickType_t s_battery_last_tick;

static void sync_control_state_to_app_state(void);
static void sync_measurements_to_app_state(void);

static const char *ina_target_name(ina226_monitor_target_t target)
{
    switch (target) {
    case INA226_TARGET_SOLAR: return "SOLAR";
    case INA226_TARGET_MODULE: return "MODULE";
    case INA226_TARGET_SOIL: return "SOIL";
    case INA226_TARGET_OUTPUT: return "OUTPUT";
    case INA226_TARGET_CHARGER:
    default: return "CHARGER";
    }
}

static size_t ina_target_index(ina226_monitor_target_t target)
{
    switch (target) {
    case INA226_TARGET_SOLAR: return 1;
    case INA226_TARGET_MODULE: return 2;
    case INA226_TARGET_SOIL: return 3;
    case INA226_TARGET_OUTPUT: return 4;
    case INA226_TARGET_CHARGER:
    default: return 0;
    }
}

static ina226_monitor_target_t ina_target_from_index(size_t index)
{
    switch (index) {
    case 1: return INA226_TARGET_SOLAR;
    case 2: return INA226_TARGET_MODULE;
    case 3: return INA226_TARGET_SOIL;
    case 4: return INA226_TARGET_OUTPUT;
    case 0:
    default: return INA226_TARGET_CHARGER;
    }
}

static const graph_metric_style_t *graph_metric_style(ina_graph_metric_t metric)
{
    if (metric < 0 || metric >= INA_GRAPH_COUNT) {
        metric = INA_GRAPH_POWER;
    }
    return &s_graph_metric_styles[metric];
}

static const char *graph_metric_title(ina_graph_metric_t metric)
{
    return graph_metric_style(metric)->title;
}

static float graph_voltage_max(ina226_monitor_target_t target)
{
    switch (target) {
    case INA226_TARGET_SOLAR:
        return 25.0f;
    case INA226_TARGET_CHARGER:
        return 15.0f;
    case INA226_TARGET_OUTPUT:
        return APP_OUTPUT_INA226_VOLTAGE_MAX_V;
    case INA226_TARGET_MODULE:
    case INA226_TARGET_SOIL:
    default:
        return 15.0f;
    }
}

static float graph_current_max(ina226_monitor_target_t target)
{
    switch (target) {
    case INA226_TARGET_CHARGER:
        return 1.5f;
    case INA226_TARGET_MODULE:
        return 2.0f;
    case INA226_TARGET_OUTPUT:
        return APP_OUTPUT_INA226_CURRENT_MAX_A;
    case INA226_TARGET_SOLAR:
    case INA226_TARGET_SOIL:
    default:
        return 3.0f;
    }
}

static float graph_power_max(ina226_monitor_target_t target)
{
    switch (target) {
    case INA226_TARGET_SOLAR:
        return 25.0f;
    case INA226_TARGET_CHARGER:
        return 15.0f;
    case INA226_TARGET_MODULE:
        return 25.0f;
    case INA226_TARGET_OUTPUT:
        return APP_OUTPUT_INA226_POWER_MAX_W;
    default:
        return graph_voltage_max(target) * graph_current_max(target);
    }
}

static float graph_metric_max(ina226_monitor_target_t target, ina_graph_metric_t metric)
{
    switch (metric) {
    case INA_GRAPH_VOLTAGE:
        return graph_voltage_max(target);
    case INA_GRAPH_CURRENT:
        return graph_current_max(target);
    case INA_GRAPH_SHUNT:
        return 100.0f;
    case INA_GRAPH_POWER:
    default:
        return graph_power_max(target);
    }
}

static uint16_t clamp_u16(float value)
{
    if (value <= 0.0f) {
        return 0;
    }
    if (value >= 65535.0f) {
        return UINT16_MAX;
    }
    return (uint16_t)(value + 0.5f);
}

static int16_t clamp_i16(float value)
{
    if (value <= -32768.0f) {
        return INT16_MIN;
    }
    if (value >= 32767.0f) {
        return INT16_MAX;
    }
    return (int16_t)(value >= 0.0f ? value + 0.5f : value - 0.5f);
}

static float history_voltage_v(const ina_history_point_t *point)
{
    return point->voltage_mv / 1000.0f;
}

static float history_current_a(const ina_history_point_t *point)
{
    return point->current_ma / 1000.0f;
}

static float history_shunt_mv(const ina_history_point_t *point)
{
    return point->shunt_centi_mv / 100.0f;
}

static float history_power_w(const ina_history_point_t *point)
{
    return history_voltage_v(point) * history_current_a(point);
}

static float graph_metric_value(const ina_history_point_t *point, ina_graph_metric_t metric)
{
    float value;
    switch (metric) {
    case INA_GRAPH_VOLTAGE:
        value = history_voltage_v(point);
        break;
    case INA_GRAPH_CURRENT:
        value = history_current_a(point);
        break;
    case INA_GRAPH_SHUNT:
        value = history_shunt_mv(point);
        break;
    case INA_GRAPH_POWER:
    default:
        value = history_power_w(point);
        break;
    }
    return value < 0.0f ? 0.0f : value;
}

static uint8_t graph_metric_r(ina_graph_metric_t metric)
{
    return graph_metric_style(metric)->r;
}

static uint8_t graph_metric_g(ina_graph_metric_t metric)
{
    return graph_metric_style(metric)->g;
}

static uint8_t graph_metric_b(ina_graph_metric_t metric)
{
    return graph_metric_style(metric)->b;
}

static const char *energy_mode_short(app_energy_mode_t mode)
{
    switch (mode) {
    case APP_ENERGY_MODE_SOLAR_PRIORITY: return "SOLAR";
    case APP_ENERGY_MODE_BATTERY_PROTECT: return "PROT";
    case APP_ENERGY_MODE_MANUAL: return "MAN";
    case APP_ENERGY_MODE_AUTO:
    default: return "AUTO";
    }
}

static app_power_channel_t power_channel_from_sample(const ina226_sample_t *sample)
{
    app_power_channel_t channel = {0};
    if (sample == NULL || !sample->online) {
        return channel;
    }
    channel.voltage_v = sample->bus_voltage_v;
    channel.current_a = sample->current_a;
    channel.power_w = sample->power_w;
    channel.online = true;
    return channel;
}

static float abs_float(float value)
{
    return value < 0.0f ? -value : value;
}

static float clamp_float(float value, float min_value, float max_value)
{
    if (value < min_value) {
        return min_value;
    }
    if (value > max_value) {
        return max_value;
    }
    return value;
}

static float estimate_soc_from_voltage(float voltage_v)
{
    const float empty_v = APP_BATTERY_ESTIMATE_EMPTY_V;
    const float full_v = APP_BATTERY_ESTIMATE_FULL_V;
    if (voltage_v <= 0.1f || full_v <= empty_v + 0.1f) {
        return -1.0f;
    }
    float soc = (voltage_v - empty_v) * 100.0f / (full_v - empty_v);
    return clamp_float(soc, 0.0f, 100.0f);
}

static bool is_battery_voltage_plausible(float voltage_v)
{
    return voltage_v >= (APP_BATTERY_ESTIMATE_EMPTY_V - 1.0f) &&
           voltage_v <= (APP_BATTERY_ESTIMATE_FULL_V + 3.0f);
}

static float pick_battery_voltage(const power_station_state_t *state)
{
    if (state == NULL) {
        return 0.0f;
    }
    if (state->external_power.online && is_battery_voltage_plausible(state->external_power.voltage_v)) {
        return state->external_power.voltage_v;
    }
    if (state->battery_supply.online && is_battery_voltage_plausible(state->battery_supply.voltage_v)) {
        return state->battery_supply.voltage_v;
    }
    if (state->charger_input.online && is_battery_voltage_plausible(state->charger_input.voltage_v)) {
        return state->charger_input.voltage_v;
    }
    return 0.0f;
}

static void update_battery_estimate(power_station_state_t *state,
                                    float battery_voltage_v,
                                    float input_power_w,
                                    float output_power_w)
{
    if (state == NULL || APP_BATTERY_CAPACITY_WH <= 0.1f) {
        return;
    }

    TickType_t now = xTaskGetTickCount();
    float voltage_soc = is_battery_voltage_plausible(battery_voltage_v) ?
                        estimate_soc_from_voltage(battery_voltage_v) : -1.0f;

    if (!s_battery_estimator_ready) {
        float initial_soc = voltage_soc >= 0.0f ? voltage_soc : state->battery.soc_percent;
        if (initial_soc <= 0.0f) {
            initial_soc = APP_BATTERY_INITIAL_SOC_PERCENT;
        }
        s_battery_estimated_wh =
            APP_BATTERY_CAPACITY_WH * clamp_float(initial_soc, 0.0f, 100.0f) / 100.0f;
        s_battery_last_tick = now;
        s_battery_estimator_ready = true;
    } else {
        float elapsed_h = (float)(now - s_battery_last_tick) * portTICK_PERIOD_MS / 3600000.0f;
        if (elapsed_h > 0.0f && elapsed_h < 1.0f) {
            s_battery_estimated_wh += (input_power_w - output_power_w) * elapsed_h;
        }
        s_battery_last_tick = now;
    }

    s_battery_estimated_wh =
        clamp_float(s_battery_estimated_wh, 0.0f, APP_BATTERY_CAPACITY_WH);

    if (voltage_soc >= 0.0f) {
        float voltage_estimated_wh = APP_BATTERY_CAPACITY_WH * voltage_soc / 100.0f;
        s_battery_estimated_wh = s_battery_estimated_wh * 0.95f + voltage_estimated_wh * 0.05f;
    }

    state->battery.soc_percent =
        clamp_float(s_battery_estimated_wh * 100.0f / APP_BATTERY_CAPACITY_WH, 0.0f, 100.0f);
    if (is_battery_voltage_plausible(battery_voltage_v)) {
        state->battery.voltage_v = battery_voltage_v;
    }
}

static app_external_power_state_t external_power_from_output_sample(const ina226_sample_t *sample)
{
    app_external_power_state_t output = {0};
    if (sample == NULL || !sample->online) {
        return output;
    }
    output.voltage_v = sample->bus_voltage_v;
    output.current_a = abs_float(sample->current_a);
    output.power_w = abs_float(sample->power_w);
    output.energy_kwh = 0.0f;
    output.frequency_hz = 0.0f;
    output.power_factor = 0.0f;
    output.online = true;
    return output;
}

static bool point_in_rect(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

static void lcd_draw_text_right(int right_x, int y, const char *text, int scale,
                                uint8_t r, uint8_t g, uint8_t b)
{
    int width = (int)strlen(text) * 6 * scale + 4;
    int x = right_x - width;
    if (x < 0) {
        x = 0;
    }
    lcd_draw_text_at(x, y, text, scale, r, g, b);
}

static void lcd_draw_cached_text_right(char *cache, size_t cache_len,
                                       int clear_x, int clear_y, int clear_w, int clear_h,
                                       int right_x, const char *text, int scale,
                                       uint8_t r, uint8_t g, uint8_t b)
{
    if (cache == NULL || cache_len == 0 || text == NULL) {
        return;
    }
    if (!s_home_right_force_redraw && strcmp(cache, text) == 0) {
        return;
    }

    APP_LOG_ON_ERROR(lcd_fill_rect(clear_x, clear_y, clear_w, clear_h, 0, 0, 0));
    lcd_draw_text_right(right_x, clear_y, text, scale, r, g, b);
    snprintf(cache, cache_len, "%s", text);
}

static void relay_apply_state(bool on)
{
#if APP_RELAY_CONTROL_ARMED
    s_relay_on = on;
    int active_level = APP_RELAY_ACTIVE_LEVEL ? 1 : 0;
    int level = on ? active_level : 1 - active_level;
    gpio_set_level(APP_RELAY_GPIO, level);
    ESP_LOGW(TAG, "220V relay GPIO%d %s level=%d active=%d",
             APP_RELAY_GPIO, on ? "DISCONNECT" : "CONNECTED", level, active_level);
    sync_control_state_to_app_state();
#else
    s_relay_on = false;
    (void)on;
#endif
}

static void fan_drive_state(bool on)
{
    s_fan_on = on;

    const int active_level = APP_FAN_ACTIVE_LEVEL ? 1 : 0;
    const int idle_level = on ? active_level : 1 - active_level;
    const uint8_t pwm_percent = on ? FAN_PWM_ON_PERCENT : 0;

    if (s_fan_pwm_ready) {
        if (pwm_percent == 0 || pwm_percent >= 100) {
            APP_LOG_ON_ERROR(ledc_stop(FAN_PWM_MODE, FAN_PWM_CHANNEL, idle_level));
        } else {
            uint32_t high_duty = (FAN_PWM_MAX_DUTY * pwm_percent) / 100U;
            if (active_level == 0) {
                high_duty = FAN_PWM_MAX_DUTY - high_duty;
            }
            APP_LOG_ON_ERROR(ledc_set_duty(FAN_PWM_MODE, FAN_PWM_CHANNEL, high_duty));
            APP_LOG_ON_ERROR(ledc_update_duty(FAN_PWM_MODE, FAN_PWM_CHANNEL));
        }
    } else {
        gpio_set_level(APP_FAN_GPIO, idle_level);
    }

    ESP_LOGW(TAG, "Fan GPIO%d %s drive=%s level=%d active=%d pwm=%u%% manual=%d auto=%d",
             APP_FAN_GPIO, on ? "ON" : "OFF", s_fan_pwm_ready ? "open-drain-ledc" : "gpio",
             idle_level, active_level, pwm_percent,
             s_fan_manual_on ? 1 : 0, s_fan_auto_on ? 1 : 0);
    sync_control_state_to_app_state();
}

static void fan_update_output(void)
{
    fan_drive_state(s_fan_manual_on || s_fan_auto_on);
}

static void fan_apply_manual_state(bool on)
{
    s_fan_manual_on = on;
    fan_update_output();
}

static void fan_apply_auto_state(bool on)
{
    if (s_fan_auto_on == on) {
        return;
    }
    s_fan_auto_on = on;
    fan_update_output();
    s_control_dirty_mask |= CONTROL_DIRTY_FAN;
    s_home_left_dirty = true;
}

static uint32_t tracker_servo_pulse_to_duty(uint32_t pulse_us)
{
    return (pulse_us * TRACKER_SERVO_DUTY_MAX + TRACKER_SERVO_PERIOD_US / 2) /
           TRACKER_SERVO_PERIOD_US;
}

static uint32_t tracker_servo_clamp_pulse(int pulse_us)
{
    if (pulse_us < TRACKER_SERVO_MIN_US) {
        return TRACKER_SERVO_MIN_US;
    }
    if (pulse_us > TRACKER_SERVO_MAX_US) {
        return TRACKER_SERVO_MAX_US;
    }
    return (uint32_t)pulse_us;
}

static esp_err_t tracker_servo_config_channel(gpio_num_t gpio,
                                              ledc_channel_t channel,
                                              uint32_t pulse_us)
{
    gpio_reset_pin(gpio);
    ledc_channel_config_t channel_conf = {
        .gpio_num = gpio,
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .channel = channel,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = TRACKER_SERVO_TIMER,
        .duty = tracker_servo_pulse_to_duty(pulse_us),
        .hpoint = 0,
    };
    return ledc_channel_config(&channel_conf);
}

static esp_err_t tracker_servo_init_pwm(void)
{
    if (s_tracker_servo_ready) {
        return ESP_OK;
    }

    ledc_timer_config_t timer_conf = {
        .speed_mode = LEDC_LOW_SPEED_MODE,
        .duty_resolution = TRACKER_SERVO_DUTY_RES,
        .timer_num = TRACKER_SERVO_TIMER,
        .freq_hz = TRACKER_SERVO_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer_conf), TAG, "tracker servo timer failed");
    ESP_RETURN_ON_ERROR(tracker_servo_config_channel(APP_SERVO_1_GPIO,
                                                     TRACKER_SERVO17_CHANNEL,
                                                     s_servo17_pulse_us),
                        TAG, "tracker servo17 channel failed");
    ESP_RETURN_ON_ERROR(tracker_servo_config_channel(APP_SERVO_2_GPIO,
                                                     TRACKER_SERVO18_CHANNEL,
                                                     s_servo18_pulse_us),
                        TAG, "tracker servo18 channel failed");
    s_tracker_servo_ready = true;
    return ESP_OK;
}

static void tracker_servo_release(void)
{
    if (!s_tracker_servo_ready) {
        return;
    }
    APP_LOG_ON_ERROR(ledc_stop(LEDC_LOW_SPEED_MODE, TRACKER_SERVO17_CHANNEL, 0));
    APP_LOG_ON_ERROR(ledc_stop(LEDC_LOW_SPEED_MODE, TRACKER_SERVO18_CHANNEL, 0));
    gpio_set_direction(APP_SERVO_1_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_direction(APP_SERVO_2_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(APP_SERVO_1_GPIO, 0);
    gpio_set_level(APP_SERVO_2_GPIO, 0);
    s_tracker_servo_ready = false;
}

static esp_err_t tracker_servo_write_pulse(ledc_channel_t channel, uint32_t pulse_us)
{
    ESP_RETURN_ON_ERROR(ledc_set_duty(LEDC_LOW_SPEED_MODE, channel,
                                      tracker_servo_pulse_to_duty(pulse_us)),
                        TAG, "tracker servo set duty failed");
    return ledc_update_duty(LEDC_LOW_SPEED_MODE, channel);
}

static uint32_t tracker_servo_next_pulse(uint32_t current, uint32_t target)
{
    int diff = (int)target - (int)current;
    if (diff > 0) {
        if (diff <= TRACKER_SERVO_SMOOTH_STEP_US) {
            return target;
        }
        return current + TRACKER_SERVO_SMOOTH_STEP_US;
    }
    if (diff < 0) {
        if (-diff <= TRACKER_SERVO_SMOOTH_STEP_US) {
            return target;
        }
        return current - TRACKER_SERVO_SMOOTH_STEP_US;
    }
    return current;
}

static void tracker_servo_write_pair(void)
{
    APP_LOG_ON_ERROR(tracker_servo_write_pulse(TRACKER_SERVO17_CHANNEL, s_servo17_pulse_us));
    APP_LOG_ON_ERROR(tracker_servo_write_pulse(TRACKER_SERVO18_CHANNEL, s_servo18_pulse_us));
}

static void tracker_servo_move_to(uint32_t target17, uint32_t target18)
{
    if (tracker_servo_init_pwm() != ESP_OK) {
        return;
    }

    target17 = tracker_servo_clamp_pulse((int)target17);
    target18 = tracker_servo_clamp_pulse((int)target18);
    while (s_servo17_pulse_us != target17 || s_servo18_pulse_us != target18) {
        s_servo17_pulse_us = tracker_servo_next_pulse(s_servo17_pulse_us, target17);
        s_servo18_pulse_us = tracker_servo_next_pulse(s_servo18_pulse_us, target18);
        tracker_servo_write_pair();
        vTaskDelay(pdMS_TO_TICKS(TRACKER_SERVO_SMOOTH_DELAY_MS));
    }

    ESP_LOGW(TAG, "Tracker target reached: GPIO%d=%uus GPIO%d=%uus",
             APP_SERVO_1_GPIO, (unsigned)s_servo17_pulse_us,
             APP_SERVO_2_GPIO, (unsigned)s_servo18_pulse_us);
}

static void tracker_servo_center_and_release(void)
{
    s_tracker_target_offset_us = 0;
    tracker_servo_move_to(TRACKER_SERVO_CENTER_US, TRACKER_SERVO_CENTER_US);
    ESP_LOGW(TAG, "Tracker servo center before disable");
    vTaskDelay(pdMS_TO_TICKS(TRACKER_SERVO_CENTER_HOLD_MS));
    tracker_servo_release();
}

static void tracker_servo_center_hold(void)
{
    s_tracker_target_offset_us = 0;
    tracker_servo_move_to(TRACKER_SERVO_CENTER_US, TRACKER_SERVO_CENTER_US);
    vTaskDelay(pdMS_TO_TICKS(700));
    ESP_LOGW(TAG, "Tracker servo centered before light target calculation");
}

static void tracker_update_from_light(TickType_t now)
{
    if (!s_tracker_enabled) {
        tracker_servo_release();
        return;
    }
    if (!s_tracker_force_adjust &&
        now - s_last_tracker_adjust_tick < pdMS_TO_TICKS(TRACKER_ADJUST_PERIOD_MS)) {
        return;
    }

    const environment_bh1750_sample_t *addr0 = &s_environment_sample.bh1750[0];
    const environment_bh1750_sample_t *addr1 = &s_environment_sample.bh1750[1];
    if (!addr0->online || !addr1->online) {
        ESP_LOGW(TAG, "Tracker waits for two BH1750 samples: addr0=%d addr1=%d",
                 addr0->online ? 1 : 0, addr1->online ? 1 : 0);
        s_tracker_force_adjust = false;
        s_last_tracker_adjust_tick = now;
        return;
    }

    float diff = addr1->lux - addr0->lux;
    float sum_lux = addr1->lux + addr0->lux;
    float max_lux = addr1->lux > addr0->lux ? addr1->lux : addr0->lux;
    if (max_lux < TRACKER_LIGHT_MIN_USABLE_LUX || sum_lux < 1.0f) {
        ESP_LOGI(TAG, "Tracker light too weak/noisy: addr0=%.1f addr1=%.1f",
                 addr0->lux, addr1->lux);
        s_tracker_force_adjust = false;
        s_last_tracker_adjust_tick = now;
        return;
    }

    float deadband = TRACKER_LIGHT_DEADBAND_LUX;
    float ratio_band = max_lux * TRACKER_LIGHT_DEADBAND_RATIO;
    if (ratio_band > deadband) {
        deadband = ratio_band;
    }

    float abs_diff = diff >= 0.0f ? diff : -diff;
    if (abs_diff <= deadband) {
        ESP_LOGI(TAG, "Tracker balanced enough: addr0=%.1f addr1=%.1f deadband=%.1f",
                 addr0->lux, addr1->lux, deadband);
        s_tracker_force_adjust = false;
        s_last_tracker_adjust_tick = now;
        return;
    }

    float normalized = diff / sum_lux;
    if (normalized > 1.0f) {
        normalized = 1.0f;
    } else if (normalized < -1.0f) {
        normalized = -1.0f;
    }

    float scaled = normalized / TRACKER_LIGHT_FULL_DIFF_RATIO;
    if (scaled > 1.0f) {
        scaled = 1.0f;
    } else if (scaled < -1.0f) {
        scaled = -1.0f;
    }

    float offset_f = scaled * (float)TRACKER_SERVO_MAX_OFFSET_US;
    s_tracker_target_offset_us =
        offset_f >= 0.0f ? (int)(offset_f + 0.5f) : (int)(offset_f - 0.5f);

    /*
     * The measured installation is opposite to the first bench assumption:
     * ADDR=1 brighter now drives APP_SERVO_1_GPIO lower and APP_SERVO_2_GPIO higher.
     * ADDR=0 brighter naturally swaps because the target offset becomes negative.
     */
    uint32_t target17 = tracker_servo_clamp_pulse(TRACKER_SERVO_CENTER_US -
                                                  s_tracker_target_offset_us);
    uint32_t target18 = tracker_servo_clamp_pulse(TRACKER_SERVO_CENTER_US +
                                                  s_tracker_target_offset_us);
    ESP_LOGW(TAG,
             "Tracker target: addr0=%.1f addr1=%.1f diff=%.1f norm=%.3f offset=%dus -> GPIO%d=%uus GPIO%d=%uus",
             addr0->lux, addr1->lux, diff, normalized, s_tracker_target_offset_us,
             APP_SERVO_1_GPIO, (unsigned)target17,
             APP_SERVO_2_GPIO, (unsigned)target18);
    tracker_servo_move_to(target17, target18);
    s_tracker_force_adjust = false;
    s_last_tracker_adjust_tick = now;
}

static void sync_control_state_to_app_state(void)
{
    power_station_state_t state;
    app_state_get(&state);
    state.output_220v_connected = !s_relay_on;
    state.fan_on = s_fan_on;
    state.fan_manual_on = s_fan_manual_on;
    state.fan_auto_on = s_fan_auto_on;
    state.fan_pwm_percent = s_fan_on ? FAN_PWM_ON_PERCENT : 0;
    state.tracker_enabled = s_tracker_enabled;
    app_state_set(&state);
}

static esp_err_t fan_pwm_init_safe(void)
{
    const int active_level = APP_FAN_ACTIVE_LEVEL ? 1 : 0;
    const int off_level = 1 - active_level;

    gpio_reset_pin(APP_FAN_GPIO);
    ESP_RETURN_ON_ERROR(gpio_set_direction(APP_FAN_GPIO, GPIO_MODE_OUTPUT_OD),
                        TAG, "fan open-drain direction failed");
    ESP_RETURN_ON_ERROR(gpio_set_pull_mode(APP_FAN_GPIO, off_level ? GPIO_PULLUP_ONLY : GPIO_PULLDOWN_ONLY),
                        TAG, "fan pull mode failed");
    ESP_RETURN_ON_ERROR(gpio_set_level(APP_FAN_GPIO, off_level), TAG, "fan safe level failed");

    ledc_timer_config_t timer_conf = {
        .speed_mode = FAN_PWM_MODE,
        .duty_resolution = LEDC_TIMER_10_BIT,
        .timer_num = FAN_PWM_TIMER,
        .freq_hz = FAN_PWM_FREQ_HZ,
        .clk_cfg = LEDC_AUTO_CLK,
    };
    ESP_RETURN_ON_ERROR(ledc_timer_config(&timer_conf), TAG, "fan LEDC timer failed");

    ledc_channel_config_t channel_conf = {
        .gpio_num = APP_FAN_GPIO,
        .speed_mode = FAN_PWM_MODE,
        .channel = FAN_PWM_CHANNEL,
        .intr_type = LEDC_INTR_DISABLE,
        .timer_sel = FAN_PWM_TIMER,
        .duty = FAN_PWM_MAX_DUTY,
        .hpoint = 0,
    };
    ESP_RETURN_ON_ERROR(ledc_channel_config(&channel_conf), TAG, "fan LEDC channel failed");
    ESP_RETURN_ON_ERROR(ledc_stop(FAN_PWM_MODE, FAN_PWM_CHANNEL, off_level),
                        TAG, "fan LEDC safe stop failed");

    ESP_LOGW(TAG, "Fan GPIO%d configured as JY003 low-active open-drain PWM, off_level=%d freq=%dHz",
             APP_FAN_GPIO, off_level, FAN_PWM_FREQ_HZ);
    return ESP_OK;
}

static void actuator_init_safe(void)
{
#if APP_RELAY_CONTROL_ARMED
    int relay_active = APP_RELAY_ACTIVE_LEVEL ? 1 : 0;
    gpio_set_level(APP_RELAY_GPIO, 1 - relay_active);
    gpio_config_t relay_conf = {
        .pin_bit_mask = 1ULL << APP_RELAY_GPIO,
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = (1 - relay_active) ? GPIO_PULLUP_ENABLE : GPIO_PULLUP_DISABLE,
        .pull_down_en = (1 - relay_active) ? GPIO_PULLDOWN_DISABLE : GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    APP_LOG_ON_ERROR(gpio_config(&relay_conf));
    relay_apply_state(false);
#else
    ESP_LOGW(TAG, "Relay GPIO%d is not armed", APP_RELAY_GPIO);
#endif

    s_fan_pwm_ready = fan_pwm_init_safe() == ESP_OK;
    s_fan_manual_on = false;
    s_fan_auto_on = false;
    fan_update_output();

    s_tracker_enabled = false;
    sync_control_state_to_app_state();
    s_touch_was_pressed = false;
    s_last_toggle_tick = 0;
    s_last_ui_action_tick = 0;
}

void display_app_set_220v_output_connected(bool connected)
{
    relay_apply_state(!connected);
    s_control_dirty_mask |= CONTROL_DIRTY_RELAY;
    s_home_left_dirty = true;
}

void display_app_set_fan_manual(bool on)
{
    fan_apply_manual_state(on);
    s_control_dirty_mask |= CONTROL_DIRTY_FAN;
    s_home_left_dirty = true;
}

void display_app_set_tracker_enabled(bool enabled)
{
    s_tracker_enabled = enabled;
    if (!enabled) {
        s_tracker_force_adjust = false;
        tracker_servo_center_and_release();
    } else {
        s_tracker_force_adjust = true;
        tracker_servo_center_hold();
        tracker_update_from_light(xTaskGetTickCount());
    }
    ESP_LOGW(TAG, "Solar tracker servo motion %s", enabled ? "ENABLED" : "DISABLED");
    sync_control_state_to_app_state();
    s_control_dirty_mask |= CONTROL_DIRTY_TRACK;
    s_home_left_dirty = true;
}
static void ds18b20_release_bus(void)
{
    gpio_set_direction(APP_DS18B20_GPIO, GPIO_MODE_INPUT);
    gpio_set_pull_mode(APP_DS18B20_GPIO, GPIO_PULLUP_ONLY);
}

static void ds18b20_drive_low(void)
{
    gpio_set_direction(APP_DS18B20_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(APP_DS18B20_GPIO, 0);
}

static bool ds18b20_reset(void)
{
    ds18b20_drive_low();
    esp_rom_delay_us(480);
    ds18b20_release_bus();
    esp_rom_delay_us(70);
    bool present = gpio_get_level(APP_DS18B20_GPIO) == 0;
    esp_rom_delay_us(410);
    return present;
}

static void ds18b20_write_bit(bool bit)
{
    ds18b20_drive_low();
    if (bit) {
        esp_rom_delay_us(6);
        ds18b20_release_bus();
        esp_rom_delay_us(64);
    } else {
        esp_rom_delay_us(60);
        ds18b20_release_bus();
        esp_rom_delay_us(10);
    }
}

static bool ds18b20_read_bit(void)
{
    ds18b20_drive_low();
    esp_rom_delay_us(6);
    ds18b20_release_bus();
    esp_rom_delay_us(9);
    bool bit = gpio_get_level(APP_DS18B20_GPIO) != 0;
    esp_rom_delay_us(55);
    return bit;
}

static void ds18b20_write_byte(uint8_t value)
{
    for (int i = 0; i < 8; i++) {
        ds18b20_write_bit(((value >> i) & 0x01) != 0);
    }
}

static uint8_t ds18b20_read_byte(void)
{
    uint8_t value = 0;
    for (int i = 0; i < 8; i++) {
        if (ds18b20_read_bit()) {
            value |= (uint8_t)(1u << i);
        }
    }
    return value;
}

static bool ds18b20_read_temperature(float *temperature_c)
{
    if (temperature_c == NULL || !ds18b20_reset()) {
        return false;
    }

    ds18b20_write_byte(0xCC); /* Skip ROM: one sensor on the bus. */
    ds18b20_write_byte(0x44); /* Convert T. */
    vTaskDelay(pdMS_TO_TICKS(750));

    if (!ds18b20_reset()) {
        return false;
    }
    ds18b20_write_byte(0xCC);
    ds18b20_write_byte(0xBE); /* Read scratchpad. */

    uint8_t temp_lsb = ds18b20_read_byte();
    uint8_t temp_msb = ds18b20_read_byte();
    int16_t raw = (int16_t)(((uint16_t)temp_msb << 8) | temp_lsb);
    *temperature_c = raw / 16.0f;
    return true;
}

static void update_internal_temperature(void)
{
    float temp_c = 0.0f;
    bool online = ds18b20_read_temperature(&temp_c);
    s_internal_temp_online = online;
    if (online) {
        s_internal_temp_c = temp_c;
        if (s_internal_temp_c >= INTERNAL_FAN_ON_C) {
            fan_apply_auto_state(true);
        } else if (s_internal_temp_c <= INTERNAL_FAN_OFF_C) {
            fan_apply_auto_state(false);
        }
    } else {
        fan_apply_auto_state(false);
    }
    s_home_left_dirty = true;
}

static void update_environment_sensors(void)
{
    (void)environment_monitor_read(&s_environment_sample);
}

#if APP_PZEM_ENABLE
static void update_pzem_meter(void)
{
    app_external_power_state_t sample = {0};
    esp_err_t err = pzem_meter_read(&sample);
    if (err == ESP_OK) {
        s_pzem_sample = sample;
    } else {
        memset(&s_pzem_sample, 0, sizeof(s_pzem_sample));
    }
    pzem_meter_get_diagnostic(&s_pzem_diag);
    s_pzem_dirty = true;
}

static void pzem_poll_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(1000));
    while (true) {
        update_pzem_meter();
        sync_measurements_to_app_state();
        vTaskDelay(pdMS_TO_TICKS(PZEM_PERIOD_MS));
    }
}
#endif

static void touch_release_collector_reset(void)
{
    s_touch_was_pressed = false;
    s_touch_press_sum_x = 0;
    s_touch_press_sum_y = 0;
    s_touch_press_count = 0;
}

static bool touch_sample_pressed(const touch_sample_t *touch)
{
    return touch != NULL && touch->online && touch->pressed;
}

static void display_backlight_sleep(void)
{
    if (!s_backlight_on) {
        return;
    }
    lcd_set_backlight(false);
    s_backlight_on = false;
    s_wake_touch_guard = false;
    touch_release_collector_reset();
    ESP_LOGW(TAG, "LCD backlight OFF after %d ms idle", BACKLIGHT_IDLE_TIMEOUT_MS);
}

static void display_backlight_wake_from_touch(TickType_t now)
{
    s_last_user_activity_tick = now;
    if (s_backlight_on) {
        return;
    }
    lcd_set_backlight(true);
    s_backlight_on = true;
    s_wake_touch_guard = true;
    touch_release_collector_reset();
    s_ui_dirty = true;
    ESP_LOGW(TAG, "LCD backlight ON by touch; wake touch will be ignored");
}

static void display_backlight_check_idle(TickType_t now)
{
    if (s_backlight_on &&
        now - s_last_user_activity_tick >= pdMS_TO_TICKS(BACKLIGHT_IDLE_TIMEOUT_MS)) {
        display_backlight_sleep();
    }
}

static bool touch_consume_release_raw(const touch_sample_t *touch,
                                      uint16_t *raw_x, uint16_t *raw_y)
{
    bool pressed = touch != NULL && touch->online && touch->pressed;
    if (pressed) {
        if (!s_touch_was_pressed) {
            s_touch_press_sum_x = 0;
            s_touch_press_sum_y = 0;
            s_touch_press_count = 0;
        }
        if (display_touch_raw_pair_usable(touch->raw_x, touch->raw_y)) {
            s_touch_press_sum_x += touch->raw_x;
            s_touch_press_sum_y += touch->raw_y;
            if (s_touch_press_count < UINT16_MAX) {
                s_touch_press_count++;
            }
        }
        s_touch_was_pressed = true;
        return false;
    }

    if (s_touch_was_pressed) {
        uint16_t count = s_touch_press_count;
        uint32_t sum_x = s_touch_press_sum_x;
        uint32_t sum_y = s_touch_press_sum_y;
        touch_release_collector_reset();
        if (count == 0) {
            return false;
        }
        *raw_x = (uint16_t)(sum_x / count);
        *raw_y = (uint16_t)(sum_y / count);
        return true;
    }

    return false;
}

static bool ui_consume_touch_press(const touch_sample_t *touch, int *screen_x, int *screen_y)
{
    uint16_t raw_x = 0;
    uint16_t raw_y = 0;
    if (!touch_consume_release_raw(touch, &raw_x, &raw_y)) {
        return false;
    }
    if (!display_touch_raw_values_to_screen(raw_x, raw_y, screen_x, screen_y)) {
        return false;
    }
    ESP_LOGW(TAG, "UI touch release raw x=%u y=%u -> x=%d y=%d",
             raw_x, raw_y, *screen_x, *screen_y);
    return true;
}

static bool ui_debounce_ready(TickType_t now)
{
    if (now - s_last_ui_action_tick < pdMS_TO_TICKS(UI_ACTION_DEBOUNCE_MS)) {
        ESP_LOGW(TAG, "UI touch ignored by debounce");
        return false;
    }
    return true;
}

static bool ui_toggle_ready(TickType_t now)
{
    if (now - s_last_toggle_tick < pdMS_TO_TICKS(TOGGLE_DEBOUNCE_MS)) {
        ESP_LOGW(TAG, "Toggle ignored by debounce");
        return false;
    }
    s_last_toggle_tick = now;
    return true;
}

static void ui_switch_view(app_view_t view, TickType_t now)
{
    s_view = view;
    s_ui_dirty = true;
    s_last_ui_action_tick = now;
}

static void ui_open_ina_data(ina226_monitor_target_t target, TickType_t now)
{
    s_selected_ina_target = target;
    ui_switch_view(APP_VIEW_INA226_DATA, now);
}

static void graph_metric_cycle(void)
{
    size_t index = ina_target_index(s_selected_ina_target);
    s_graph_metric[index] = (ina_graph_metric_t)((s_graph_metric[index] + 1) % INA_GRAPH_COUNT);
    ESP_LOGW(TAG, "INA226 %s graph switched to %s",
             ina_target_name(s_selected_ina_target), graph_metric_title(s_graph_metric[index]));
}

static void history_push(ina226_monitor_target_t target, const ina226_sample_t *sample)
{
    if (sample == NULL) {
        return;
    }
    ina_history_t *history = &s_history[ina_target_index(target)];
    ina_history_point_t *point = &history->points[history->next];
    point->valid = sample->online ? 1 : 0;
    point->voltage_mv = clamp_u16(sample->bus_voltage_v * 1000.0f);
    point->current_ma = clamp_i16(sample->current_a * 1000.0f);
    point->shunt_centi_mv = clamp_i16(sample->shunt_voltage_mv * 100.0f);
    history->next = (history->next + 1) % GRAPH_POINTS;
    if (history->count < GRAPH_POINTS) {
        history->count++;
    }
}

static void read_ina_target_and_store(ina226_monitor_target_t target)
{
    size_t index = ina_target_index(target);
    (void)ina226_monitor_read_target(target, &s_latest_samples[index]);
    history_push(target, &s_latest_samples[index]);
}

static void sample_all_ina_targets(void)
{
    for (size_t i = 0; i < INA_TARGET_COUNT; i++) {
        read_ina_target_and_store(ina_target_from_index(i));
    }
}

static void sync_measurements_to_app_state(void)
{
    power_station_state_t state;
    app_state_get(&state);

    state.charger_input = power_channel_from_sample(&s_latest_samples[ina_target_index(INA226_TARGET_CHARGER)]);
    state.solar_input = power_channel_from_sample(&s_latest_samples[ina_target_index(INA226_TARGET_SOLAR)]);
    state.battery_supply = power_channel_from_sample(&s_latest_samples[ina_target_index(INA226_TARGET_MODULE)]);
    state.soil_input = power_channel_from_sample(&s_latest_samples[ina_target_index(INA226_TARGET_SOIL)]);
    state.external_power =
        external_power_from_output_sample(&s_latest_samples[ina_target_index(INA226_TARGET_OUTPUT)]);

    state.environment.internal_temp_online = s_internal_temp_online;
    if (s_internal_temp_online) {
        state.environment.internal_temp_c = s_internal_temp_c;
        state.battery.temperature_c = s_internal_temp_c;
    }
    state.environment.ambient_online = s_environment_sample.bme280_online;
    if (s_environment_sample.bme280_online) {
        state.environment.ambient_temp_c = s_environment_sample.temperature_c;
        state.environment.ambient_humidity_percent = s_environment_sample.humidity_percent;
        state.environment.ambient_pressure_hpa = s_environment_sample.pressure_hpa;
    }
    state.environment.illuminance_1_online = s_environment_sample.bh1750[0].online;
    state.environment.illuminance_2_online = s_environment_sample.bh1750[1].online;
    state.environment.illuminance_1_lux = s_environment_sample.bh1750[0].lux;
    state.environment.illuminance_2_lux = s_environment_sample.bh1750[1].lux;
    state.environment.illuminance_online = state.environment.illuminance_1_online ||
                                           state.environment.illuminance_2_online;
    if (state.environment.illuminance_1_online && state.environment.illuminance_2_online) {
        state.environment.illuminance_lux =
            (state.environment.illuminance_1_lux + state.environment.illuminance_2_lux) * 0.5f;
    } else if (state.environment.illuminance_1_online) {
        state.environment.illuminance_lux = state.environment.illuminance_1_lux;
    } else if (state.environment.illuminance_2_online) {
        state.environment.illuminance_lux = state.environment.illuminance_2_lux;
    }
    float module_output_w = state.battery_supply.online ? abs_float(state.battery_supply.power_w) : 0.0f;
    float external_output_w = state.external_power.online ? abs_float(state.external_power.power_w) : 0.0f;
    state.output_power_w = module_output_w + external_output_w;

    float battery_voltage_v = pick_battery_voltage(&state);

    float input_power_w = 0.0f;
    if (state.charger_input.online) {
        input_power_w += abs_float(state.charger_input.power_w);
    }
    if (state.solar_input.online) {
        input_power_w += abs_float(state.solar_input.power_w);
    }
    float net_power_w = input_power_w - state.output_power_w;
    update_battery_estimate(&state, battery_voltage_v, input_power_w, state.output_power_w);
    state.battery.current_a = is_battery_voltage_plausible(battery_voltage_v) ?
                              net_power_w / battery_voltage_v : 0.0f;
    state.battery.charging = net_power_w > APP_ENERGY_MIN_RUNTIME_POWER_W;

    if (state.battery.soc_percent > 0.0f &&
        APP_BATTERY_CAPACITY_WH > 0.1f &&
        state.output_power_w >= APP_ENERGY_MIN_RUNTIME_POWER_W) {
        float remain_wh = APP_BATTERY_CAPACITY_WH * state.battery.soc_percent / 100.0f;
        state.remaining_runtime_h = remain_wh / state.output_power_w;
    } else {
        state.remaining_runtime_h = -1.0f;
    }

    app_state_set(&state);
}

static void apply_simple_energy_policy(void)
{
    power_station_state_t state;
    app_state_get(&state);

    bool temp_online = state.environment.internal_temp_online;
    bool low_soc = state.battery.soc_percent > 0.0f &&
                   state.battery.soc_percent <= APP_ENERGY_LOW_SOC_PERCENT;
    bool soc_recovered = state.battery.soc_percent >= APP_ENERGY_RECOVER_SOC_PERCENT;
    bool temp_warn = temp_online && state.environment.internal_temp_c >= APP_ENERGY_INTERNAL_WARN_C;
    bool temp_limit = temp_online && state.environment.internal_temp_c >= APP_ENERGY_INTERNAL_LIMIT_C;
    bool temp_recovered = !temp_online || state.environment.internal_temp_c <= APP_ENERGY_INTERNAL_RECOVER_C;
    bool must_cut_output = low_soc || temp_limit;
    bool can_clear_cutoff = soc_recovered && temp_recovered;

    uint32_t alarms = APP_ALARM_NONE;
    if (low_soc) {
        alarms |= APP_ALARM_BATTERY_LOW;
    }
    if (temp_warn) {
        alarms |= APP_ALARM_INTERNAL_OVER_TEMP;
    }

    if (state.mode != APP_ENERGY_MODE_MANUAL) {
        state.mode = must_cut_output || state.smart_output_cutoff ?
                     APP_ENERGY_MODE_BATTERY_PROTECT : APP_ENERGY_MODE_AUTO;
    }

    if (must_cut_output) {
        if (!state.smart_output_cutoff) {
            ESP_LOGW(TAG, "Smart power cutoff: soc=%.1f%% temp=%.1fC",
                     state.battery.soc_percent,
                     temp_online ? state.environment.internal_temp_c : -100.0f);
        }
        state.smart_output_cutoff = true;
    } else if (state.smart_output_cutoff && can_clear_cutoff) {
        ESP_LOGW(TAG, "Smart power cutoff cleared; 220V output stays under manual control");
        state.smart_output_cutoff = false;
        if (state.mode != APP_ENERGY_MODE_MANUAL) {
            state.mode = APP_ENERGY_MODE_AUTO;
        }
    }

    state.alarm_flags = alarms;
    app_state_set(&state);

    if (must_cut_output && !s_relay_on) {
        relay_apply_state(true);
    }

    s_control_dirty_mask |= CONTROL_DIRTY_RELAY;
    s_home_left_dirty = true;
}

static void lcd_draw_battery_runtime(void)
{
    char battery_line[32];
    char runtime_line[32];
    power_station_state_t state;
    app_state_get(&state);

    if (state.battery.soc_percent <= 0.0f) {
        snprintf(battery_line, sizeof(battery_line), "BAT --%%");
        snprintf(runtime_line, sizeof(runtime_line), "TIME --");
    } else if (state.remaining_runtime_h <= 0.0f) {
        snprintf(battery_line, sizeof(battery_line), "BAT %.0f%%", state.battery.soc_percent);
        snprintf(runtime_line, sizeof(runtime_line), "TIME --");
    } else {
        int total_minutes = (int)(state.remaining_runtime_h * 60.0f + 0.5f);
        snprintf(battery_line, sizeof(battery_line), "BAT %.0f%%", state.battery.soc_percent);
        snprintf(runtime_line, sizeof(runtime_line), "TIME %02d:%02d",
                 total_minutes / 60, total_minutes % 60);
    }

    lcd_draw_cached_text_right(s_home_battery_cache, sizeof(s_home_battery_cache),
                               246, 44, 218, 22, 462,
                               battery_line, 2, 180, 255, 180);
    lcd_draw_cached_text_right(s_home_runtime_cache, sizeof(s_home_runtime_cache),
                               246, 72, 218, 22, 462,
                               runtime_line, 2, 180, 255, 180);
}

static bool ui_handle_control_touch(int x, int y, TickType_t now)
{
    if (point_in_rect(x, y, POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H)) {
        ESP_LOGW(TAG, "Control hit: BACK");
        ui_switch_view(APP_VIEW_HOME, now);
        return true;
    }
    if (point_in_rect(x, y, CONTROL_LEFT_TILE_X, CONTROL_TOP_TILE_Y,
                      CONTROL_TILE_W, CONTROL_TILE_H)) {
        ESP_LOGW(TAG, "Control hit: 220V OUT");
        if (!ui_toggle_ready(now)) {
            return false;
        }
        relay_apply_state(!s_relay_on);
        s_control_dirty_mask |= CONTROL_DIRTY_RELAY;
        s_last_ui_action_tick = now;
        return true;
    }
    if (point_in_rect(x, y, CONTROL_RIGHT_TILE_X, CONTROL_TOP_TILE_Y,
                      CONTROL_TILE_W, CONTROL_TILE_H)) {
        ESP_LOGW(TAG, "Control hit: FAN");
        if (!ui_toggle_ready(now)) {
            return false;
        }
        fan_apply_manual_state(!s_fan_manual_on);
        s_control_dirty_mask |= CONTROL_DIRTY_FAN;
        s_last_ui_action_tick = now;
        return true;
    }
    if (point_in_rect(x, y, CONTROL_LEFT_TILE_X, CONTROL_BOTTOM_TILE_Y,
                      CONTROL_TILE_W, CONTROL_TILE_H)) {
        ESP_LOGW(TAG, "Control hit: TRACK");
        if (!ui_toggle_ready(now)) {
            return false;
        }
        display_app_set_tracker_enabled(!s_tracker_enabled);
        s_last_ui_action_tick = now;
        return true;
    }
    return false;
}

static bool ui_handle_touch_press(int x, int y)
{
    TickType_t now = xTaskGetTickCount();
    ESP_LOGW(TAG, "UI touch: view=%d x=%d y=%d", (int)s_view, x, y);

    if (!ui_debounce_ready(now)) {
        return false;
    }

    if (s_view == APP_VIEW_HOME) {
        if (point_in_rect(x, y, HOME_TILE_LEFT_X, HOME_TILE_Y, HOME_TILE_W, HOME_TILE_H)) {
            ui_switch_view(APP_VIEW_INA226_POWER_MENU, now);
            return true;
        }
        if (point_in_rect(x, y, HOME_TILE_RIGHT_X, HOME_TILE_Y, HOME_TILE_W, HOME_TILE_H)) {
            ui_switch_view(APP_VIEW_CONTROL, now);
            return true;
        }
        return false;
    }

    if (s_view == APP_VIEW_INA226_POWER_MENU) {
        if (point_in_rect(x, y, POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H)) {
            ui_switch_view(APP_VIEW_HOME, now);
            return true;
        }
        if (point_in_rect(x, y, POWER_LEFT_X, POWER_TOP_Y, POWER_LEFT_W, POWER_BLOCK_H)) {
            ui_switch_view(APP_VIEW_INA226_INPUT_MENU, now);
            return true;
        }
        if (point_in_rect(x, y, POWER_LEFT_X, POWER_BOTTOM_Y, POWER_LEFT_W, POWER_BLOCK_H)) {
            ui_switch_view(APP_VIEW_INA226_OUTPUT_MENU, now);
            return true;
        }
        return false;
    }

    if (s_view == APP_VIEW_INA226_INPUT_MENU) {
        if (point_in_rect(x, y, POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H)) {
            ui_switch_view(APP_VIEW_INA226_POWER_MENU, now);
            return true;
        }
        if (point_in_rect(x, y, POWER_LEFT_X, POWER_TOP_Y, POWER_LEFT_W, POWER_BLOCK_H)) {
            ui_open_ina_data(INA226_TARGET_CHARGER, now);
            return true;
        }
        if (point_in_rect(x, y, POWER_LEFT_X, POWER_BOTTOM_Y, POWER_LEFT_W, POWER_BLOCK_H)) {
            ui_open_ina_data(INA226_TARGET_SOLAR, now);
            return true;
        }
        return false;
    }

    if (s_view == APP_VIEW_INA226_OUTPUT_MENU) {
        if (point_in_rect(x, y, POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H)) {
            ui_switch_view(APP_VIEW_INA226_POWER_MENU, now);
            return true;
        }
        if (point_in_rect(x, y, POWER_LEFT_X, POWER_TOP_Y, POWER_LEFT_W, POWER_BLOCK_H)) {
            ui_open_ina_data(INA226_TARGET_MODULE, now);
            return true;
        }
        if (point_in_rect(x, y, POWER_LEFT_X, POWER_BOTTOM_Y, POWER_LEFT_W, POWER_BLOCK_H)) {
            ui_open_ina_data(INA226_TARGET_OUTPUT, now);
            return true;
        }
        return false;
    }

    if (s_view == APP_VIEW_INA226_DATA) {
        if (point_in_rect(x, y, POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H)) {
            ui_switch_view((s_selected_ina_target == INA226_TARGET_MODULE ||
                            s_selected_ina_target == INA226_TARGET_OUTPUT) ?
                           APP_VIEW_INA226_OUTPUT_MENU : APP_VIEW_INA226_INPUT_MENU, now);
            return true;
        }
        if (point_in_rect(x, y, POWER_LEFT_X, POWER_RETURN_Y, POWER_LEFT_W, POWER_RETURN_H)) {
            graph_metric_cycle();
            s_graph_dirty = true;
            s_last_ui_action_tick = now;
            return true;
        }
        return false;
    }

    if (s_view == APP_VIEW_PZEM_DATA) {
        if (point_in_rect(x, y, POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H)) {
            ui_switch_view(APP_VIEW_INA226_OUTPUT_MENU, now);
            return true;
        }
        return false;
    }

    if (s_view == APP_VIEW_CONTROL) {
        return ui_handle_control_touch(x, y, now);
    }

    return false;
}

static void lcd_draw_home_left_status(void)
{
    char line[64];
    power_station_state_t state;
    app_state_get(&state);

    APP_LOG_ON_ERROR(lcd_fill_rect(12, 12, 230, 100, 0, 0, 0));
    lcd_draw_text_at(14, 16, "POWER STATION", 2, 0, 255, 255);
    snprintf(line, sizeof(line), "MODE %s ALM %02X",
             energy_mode_short(state.mode), (unsigned)state.alarm_flags & 0xFFu);
    lcd_draw_text_at(14, 44, line, 1, 180, 220, 255);
    snprintf(line, sizeof(line), "220V %s%s",
             s_relay_on ? "DISCONNECT" : "CONNECTED",
             state.smart_output_cutoff ? " PROT" : "");
    lcd_draw_text_at(14, 62, line, 1, 255, 220, 120);
    snprintf(line, sizeof(line), "FAN %s  TRACK %s",
             s_fan_on ? "ON" : "OFF",
             s_tracker_enabled ? "ALLOW" : "LOCK");
    lcd_draw_text_at(14, 80, line, 1, 255, 220, 120);
    if (s_internal_temp_online) {
        snprintf(line, sizeof(line), "TEMP %.1fC", s_internal_temp_c);
    } else {
        snprintf(line, sizeof(line), "TEMP --.-C");
    }
    lcd_draw_text_at(14, 98, line, 1, 180, 255, 180);
}

static void lcd_draw_home_right_status(void)
{
    char time_line[16];
    char env_line[32];
    char lux1[10];
    char lux2[10];
    power_station_state_t state;
    app_state_get(&state);

    (void)timekeeper_get_time_string(time_line, sizeof(time_line));
    lcd_draw_cached_text_right(s_home_time_cache, sizeof(s_home_time_cache),
                               246, 14, 218, 22, 462,
                               time_line, 2, 180, 220, 255);
    lcd_draw_battery_runtime();
    if (state.environment.ambient_online) {
        snprintf(env_line, sizeof(env_line), "AMB %.1fC %.0f%%",
                 state.environment.ambient_temp_c,
                 state.environment.ambient_humidity_percent);
    } else {
        snprintf(env_line, sizeof(env_line), "AMB --.-C --%%");
    }
    lcd_draw_cached_text_right(s_home_env_cache, sizeof(s_home_env_cache),
                               246, 98, 218, 14, 462,
                               env_line, 1, 180, 255, 220);
    if (state.environment.illuminance_1_online) {
        snprintf(lux1, sizeof(lux1), "%.0f", state.environment.illuminance_1_lux);
    } else {
        snprintf(lux1, sizeof(lux1), "--");
    }
    if (state.environment.illuminance_2_online) {
        snprintf(lux2, sizeof(lux2), "%.0f", state.environment.illuminance_2_lux);
    } else {
        snprintf(lux2, sizeof(lux2), "--");
    }
    snprintf(env_line, sizeof(env_line), "L1 %s L2 %s", lux1, lux2);
    lcd_draw_cached_text_right(s_home_lux_cache, sizeof(s_home_lux_cache),
                               246, 114, 218, 14, 462,
                               env_line, 1, 255, 240, 150);
    s_home_right_force_redraw = false;
}

static void lcd_draw_home_page(void)
{
    APP_LOG_ON_ERROR(lcd_fill_screen(0, 0, 0));
    APP_LOG_ON_ERROR(lcd_draw_box(HOME_STATUS_X, HOME_STATUS_Y, HOME_STATUS_W, HOME_STATUS_H,
                                 90, 90, 90));
    lcd_draw_home_left_status();
    s_home_right_force_redraw = true;
    lcd_draw_home_right_status();

    APP_LOG_ON_ERROR(lcd_draw_box(HOME_TILE_LEFT_X, HOME_TILE_Y, HOME_TILE_W, HOME_TILE_H,
                                 0, 180, 255));
    lcd_draw_text_centered(HOME_TILE_LEFT_X, HOME_TILE_Y + 34, HOME_TILE_W,
                           "POWER USE", 3, 0, 255, 255);
    lcd_draw_text_centered(HOME_TILE_LEFT_X, HOME_TILE_Y + 88, HOME_TILE_W,
                           "MONITOR", 2, 180, 220, 255);

    APP_LOG_ON_ERROR(lcd_draw_box(HOME_TILE_RIGHT_X, HOME_TILE_Y, HOME_TILE_W, HOME_TILE_H,
                                 255, 180, 0));
    lcd_draw_text_centered(HOME_TILE_RIGHT_X, HOME_TILE_Y + 38, HOME_TILE_W,
                           "SWITCH", 3, 255, 220, 0);
    lcd_draw_text_centered(HOME_TILE_RIGHT_X, HOME_TILE_Y + 88, HOME_TILE_W,
                           "220V FAN TRACK", 2, 255, 220, 120);
}

static void lcd_draw_power_menu_page(void)
{
    APP_LOG_ON_ERROR(lcd_fill_screen(0, 0, 0));
    APP_LOG_ON_ERROR(lcd_draw_box(POWER_LEFT_X, POWER_TOP_Y, POWER_LEFT_W, POWER_BLOCK_H,
                                 0, 180, 255));
    lcd_draw_text_centered(POWER_LEFT_X, POWER_TOP_Y + 38, POWER_LEFT_W,
                           "INPUT DATA", 3, 0, 255, 255);
    lcd_draw_text_centered(POWER_LEFT_X, POWER_TOP_Y + 86, POWER_LEFT_W,
                           "CHARGER PV", 2, 180, 220, 255);

    APP_LOG_ON_ERROR(lcd_draw_box(POWER_LEFT_X, POWER_BOTTOM_Y, POWER_LEFT_W, POWER_BLOCK_H,
                                 0, 200, 120));
    lcd_draw_text_centered(POWER_LEFT_X, POWER_BOTTOM_Y + 46, POWER_LEFT_W,
                           "OUTPUT DATA", 3, 0, 255, 160);
    lcd_draw_text_centered(POWER_LEFT_X, POWER_BOTTOM_Y + 94, POWER_LEFT_W,
                           "MODULE OUT INA", 2, 180, 255, 220);

    APP_LOG_ON_ERROR(lcd_draw_box(POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H,
                                 120, 180, 255));
    lcd_draw_text_centered(POWER_RETURN_X, 130, POWER_RETURN_W, "BACK", 2, 180, 220, 255);
}

static void lcd_draw_input_menu_page(void)
{
    APP_LOG_ON_ERROR(lcd_fill_screen(0, 0, 0));
    APP_LOG_ON_ERROR(lcd_draw_box(POWER_LEFT_X, POWER_TOP_Y, POWER_LEFT_W, POWER_BLOCK_H,
                                 0, 180, 255));
    lcd_draw_text_centered(POWER_LEFT_X, POWER_TOP_Y + 38, POWER_LEFT_W,
                           "CHARGER", 3, 0, 255, 255);
    lcd_draw_text_centered(POWER_LEFT_X, POWER_TOP_Y + 86, POWER_LEFT_W,
                           "0-15V 0-3A", 2, 180, 220, 255);

    APP_LOG_ON_ERROR(lcd_draw_box(POWER_LEFT_X, POWER_BOTTOM_Y, POWER_LEFT_W, POWER_BLOCK_H,
                                 0, 200, 120));
    lcd_draw_text_centered(POWER_LEFT_X, POWER_BOTTOM_Y + 46, POWER_LEFT_W,
                           "SOLAR", 3, 0, 255, 160);
    lcd_draw_text_centered(POWER_LEFT_X, POWER_BOTTOM_Y + 94, POWER_LEFT_W,
                           "0-25V 25W", 2, 180, 255, 220);

    APP_LOG_ON_ERROR(lcd_draw_box(POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H,
                                 120, 180, 255));
    lcd_draw_text_centered(POWER_RETURN_X, 130, POWER_RETURN_W, "BACK", 2, 180, 220, 255);
}

static void lcd_draw_output_menu_page(void)
{
    APP_LOG_ON_ERROR(lcd_fill_screen(0, 0, 0));
    APP_LOG_ON_ERROR(lcd_draw_box(POWER_LEFT_X, POWER_TOP_Y, POWER_LEFT_W, POWER_BLOCK_H,
                                 0, 200, 120));
    lcd_draw_text_centered(POWER_LEFT_X, POWER_TOP_Y + 38, POWER_LEFT_W,
                           "BOARD MODULE", 3, 0, 255, 160);
    lcd_draw_text_centered(POWER_LEFT_X, POWER_TOP_Y + 86, POWER_LEFT_W,
                           "0-15V 0-5A", 2, 180, 255, 220);

    APP_LOG_ON_ERROR(lcd_draw_box(POWER_LEFT_X, POWER_BOTTOM_Y, POWER_LEFT_W, POWER_BLOCK_H,
                                 255, 180, 0));
    lcd_draw_text_centered(POWER_LEFT_X, POWER_BOTTOM_Y + 46, POWER_LEFT_W,
                           "OUTPUT INA", 3, 255, 220, 0);
    lcd_draw_text_centered(POWER_LEFT_X, POWER_BOTTOM_Y + 94, POWER_LEFT_W,
                           "CH5 DC SIDE", 2, 255, 220, 120);

    APP_LOG_ON_ERROR(lcd_draw_box(POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H,
                                 120, 180, 255));
    lcd_draw_text_centered(POWER_RETURN_X, 130, POWER_RETURN_W, "BACK", 2, 180, 220, 255);
}

static void lcd_draw_ina_data_shell(void)
{
    APP_LOG_ON_ERROR(lcd_fill_screen(0, 0, 0));
    APP_LOG_ON_ERROR(lcd_draw_box(POWER_LEFT_X, POWER_RETURN_Y, POWER_LEFT_W, POWER_RETURN_H,
                                 0, 180, 255));
    APP_LOG_ON_ERROR(lcd_draw_box(POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H,
                                 120, 180, 255));
    lcd_draw_text_centered(POWER_RETURN_X, 112, POWER_RETURN_W, "BACK", 2, 180, 220, 255);
    lcd_draw_text_centered(POWER_RETURN_X, 150, POWER_RETURN_W, "EXIT", 2, 180, 220, 255);
}

static void lcd_draw_graph_point(int x, int y, uint8_t r, uint8_t g, uint8_t b)
{
    if (x < POWER_LEFT_X + 2 || y < POWER_RETURN_Y + 2 ||
        x >= POWER_LEFT_X + POWER_LEFT_W - 3 || y >= POWER_RETURN_Y + POWER_RETURN_H - 3) {
        return;
    }
    (void)lcd_fill_rect(x, y, 3, 3, r, g, b);
}

static void lcd_draw_graph_line(int x0, int y0, int x1, int y1,
                                uint8_t r, uint8_t g, uint8_t b)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int sx = x0 < x1 ? 1 : -1;
    int dy = y1 > y0 ? y0 - y1 : y1 - y0;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;

    while (true) {
        lcd_draw_graph_point(x0, y0, r, g, b);
        if (x0 == x1 && y0 == y1) {
            break;
        }
        int e2 = 2 * err;
        if (e2 >= dy) {
            err += dy;
            x0 += sx;
        }
        if (e2 <= dx) {
            err += dx;
            y0 += sy;
        }
    }
}

static void lcd_draw_ina_graph(const ina226_sample_t *sample)
{
    char line[64];
    size_t target_index = ina_target_index(s_selected_ina_target);
    ina_graph_metric_t metric = s_graph_metric[target_index];
    ina_history_t *history = &s_history[target_index];
    float max_v = graph_metric_max(s_selected_ina_target, metric);
    uint8_t cr = graph_metric_r(metric);
    uint8_t cg = graph_metric_g(metric);
    uint8_t cb = graph_metric_b(metric);

    APP_LOG_ON_ERROR(lcd_fill_rect(12, 12, 376, 296, 0, 0, 0));
    snprintf(line, sizeof(line), "%s  %s", ina_target_name(s_selected_ina_target),
             graph_metric_title(metric));
    lcd_draw_text_at(20, GRAPH_TITLE_Y, line, 2, cr, cg, cb);

    if (sample == NULL || !sample->online) {
        lcd_draw_text_at(20, 78, "NO INA226 DATA", 2, 255, 80, 80);
        snprintf(line, sizeof(line), "ERR 0X%X", sample ? (unsigned)sample->last_error : 0U);
        lcd_draw_text_at(20, 116, line, 2, 255, 255, 0);
        return;
    }

    snprintf(line, sizeof(line), "10S/P LAST12H RANGE 0-%.0f", max_v);
    lcd_draw_text_at(20, 48, line, 1, 180, 220, 255);

    APP_LOG_ON_ERROR(lcd_fill_rect(GRAPH_PLOT_X, GRAPH_PLOT_Y + GRAPH_PLOT_H,
                                  GRAPH_PLOT_W, 2, 90, 90, 90));
    APP_LOG_ON_ERROR(lcd_fill_rect(GRAPH_PLOT_X, GRAPH_PLOT_Y,
                                  2, GRAPH_PLOT_H + 2, 90, 90, 90));
    lcd_draw_text_at(GRAPH_PLOT_X + 4, GRAPH_PLOT_Y - 18, "MAX", 1, 120, 120, 120);
    lcd_draw_text_at(GRAPH_PLOT_X + 4, GRAPH_PLOT_Y + GRAPH_PLOT_H - 16, "0", 1, 120, 120, 120);

    bool column_valid[GRAPH_PLOT_W] = {0};
    int column_y[GRAPH_PLOT_W] = {0};
    uint16_t valid_count = 0;
    float last_value = 0.0f;
    for (uint16_t i = 0; i < history->count; i++) {
        uint16_t pos = (history->next + GRAPH_POINTS - history->count + i) % GRAPH_POINTS;
        const ina_history_point_t *point = &history->points[pos];
        if (!point->valid) {
            continue;
        }
        float value = graph_metric_value(point, metric);
        last_value = value;
        if (value > max_v) {
            value = max_v;
        }
        float normalized = max_v > 0.0f ? value / max_v : 0.0f;
        if (normalized < 0.0f) {
            normalized = 0.0f;
        }
        if (normalized > 1.0f) {
            normalized = 1.0f;
        }
        int column = history->count > 1 ?
                     (int)((uint32_t)i * (GRAPH_PLOT_W - 1) / (history->count - 1)) : 0;
        column_valid[column] = true;
        column_y[column] = GRAPH_PLOT_Y + GRAPH_PLOT_H - (int)(normalized * GRAPH_PLOT_H);
        valid_count++;
    }

    if (valid_count == 0) {
        lcd_draw_text_at(84, 148, "WAITING SAMPLES", 2, 180, 220, 255);
        return;
    }

    int prev_x = -1;
    int prev_y = -1;
    for (int column = 0; column < GRAPH_PLOT_W; column++) {
        if (!column_valid[column]) {
            continue;
        }
        int x = GRAPH_PLOT_X + column;
        int y = column_y[column];
        if (prev_x >= 0) {
            lcd_draw_graph_line(prev_x, prev_y, x, y, cr, cg, cb);
        } else {
            lcd_draw_graph_point(x, y, cr, cg, cb);
        }
        prev_x = x;
        prev_y = y;
    }

    snprintf(line, sizeof(line), "NOW %.3f", last_value);
    lcd_draw_text_at(20, 270, line, 2, 255, 255, 255);
}

static void lcd_draw_pzem_shell(void)
{
    APP_LOG_ON_ERROR(lcd_fill_screen(0, 0, 0));
    APP_LOG_ON_ERROR(lcd_draw_box(POWER_LEFT_X, POWER_RETURN_Y, POWER_LEFT_W, POWER_RETURN_H,
                                 255, 180, 0));
    APP_LOG_ON_ERROR(lcd_draw_box(POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H,
                                 120, 180, 255));
    lcd_draw_text_centered(POWER_RETURN_X, 112, POWER_RETURN_W, "BACK", 2, 180, 220, 255);
    lcd_draw_text_centered(POWER_RETURN_X, 150, POWER_RETURN_W, "EXIT", 2, 180, 220, 255);
}

static void lcd_draw_pzem_data(void)
{
    char line[80];

    APP_LOG_ON_ERROR(lcd_fill_rect(12, 12, 376, 296, 0, 0, 0));
    lcd_draw_text_at(20, 24, "PZEM OUTPUT", 3, 255, 220, 0);

    if (!s_pzem_sample.online) {
        lcd_draw_text_at(20, 92, "NO PZEM DATA", 3, 255, 80, 80);
        snprintf(line, sizeof(line), "ERR 0X%X RX %d/%d",
                 (unsigned)s_pzem_diag.last_error,
                 s_pzem_diag.last_rx_bytes,
                 s_pzem_diag.expected_rx_bytes);
        lcd_draw_text_at(20, 142, line, 2, 255, 220, 120);
        snprintf(line, sizeof(line), "ADDR %02X FUNC %02X C%u",
                 s_pzem_diag.last_addr, s_pzem_diag.last_func,
                 (unsigned)s_pzem_diag.last_count);
        lcd_draw_text_at(20, 176, line, 2, 180, 220, 255);
        snprintf(line, sizeof(line), "LINK %.12s", s_pzem_diag.transport);
        lcd_draw_text_at(20, 210, line, 2, 180, 255, 180);
        snprintf(line, sizeof(line), "MODE %.12s", s_pzem_diag.direction);
        lcd_draw_text_at(20, 244, line, 2, 180, 255, 255);
        snprintf(line, sizeof(line), "RX %s I%d L%d", s_pzem_diag.rx_hex,
                 s_pzem_diag.rx_idle_level, s_pzem_diag.rx_low_seen ? 1 : 0);
        lcd_draw_text_at(20, 278, line, 1, 255, 255, 255);
        return;
    }

    snprintf(line, sizeof(line), "VOLT %.1F V", s_pzem_sample.voltage_v);
    lcd_draw_text_at(26, 80, line, 2, 180, 220, 255);
    snprintf(line, sizeof(line), "CURR %.3F A", s_pzem_sample.current_a);
    lcd_draw_text_at(26, 116, line, 2, 180, 220, 255);
    snprintf(line, sizeof(line), "POWER %.1F W", s_pzem_sample.power_w);
    lcd_draw_text_at(26, 152, line, 2, 255, 220, 0);
    snprintf(line, sizeof(line), "ENERGY %.3F", s_pzem_sample.energy_kwh);
    lcd_draw_text_at(26, 188, line, 2, 180, 255, 180);
    snprintf(line, sizeof(line), "FREQ %.1F HZ", s_pzem_sample.frequency_hz);
    lcd_draw_text_at(26, 224, line, 2, 180, 255, 220);
    snprintf(line, sizeof(line), "PF %.2F", s_pzem_sample.power_factor);
    lcd_draw_text_at(26, 260, line, 2, 255, 255, 255);
}

static void lcd_draw_control_tile(int x, int y, const char *title, const char *state,
                                  uint8_t r, uint8_t g, uint8_t b)
{
    APP_LOG_ON_ERROR(lcd_fill_rect(x + 3, y + 3, CONTROL_TILE_W - 6, CONTROL_TILE_H - 6, 0, 0, 0));
    APP_LOG_ON_ERROR(lcd_draw_box(x, y, CONTROL_TILE_W, CONTROL_TILE_H, r, g, b));
    lcd_draw_text_centered(x, y + 30, CONTROL_TILE_W, title, 2, 255, 255, 255);
    lcd_draw_text_centered(x, y + 86, CONTROL_TILE_W, state, 2, r, g, b);
}
static void lcd_draw_control_relay_tile(void)
{
    power_station_state_t state;
    app_state_get(&state);
    bool over_temp = (state.alarm_flags & APP_ALARM_INTERNAL_OVER_TEMP) != 0;
    bool temp_cutoff = over_temp && state.smart_output_cutoff;

    if (over_temp) {
        lcd_draw_control_tile(CONTROL_LEFT_TILE_X, CONTROL_TOP_TILE_Y, "HIGH TEMP",
                              temp_cutoff ? "CUT OFF" : "220V WARN",
                              255, 40, 40);
        return;
    }

    lcd_draw_control_tile(CONTROL_LEFT_TILE_X, CONTROL_TOP_TILE_Y, "220V OUT",
                          s_relay_on ? "DISCONNECT" : "CONNECTED",
                          s_relay_on ? 255 : 0,
                          s_relay_on ? 120 : 255,
                          0);
}

static void lcd_draw_control_fan_tile(void)
{
    lcd_draw_control_tile(CONTROL_RIGHT_TILE_X, CONTROL_TOP_TILE_Y, "FAN",
                          s_fan_on ? "ON" : "OFF",
                          s_fan_on ? 0 : 255,
                          s_fan_on ? 255 : 180,
                          0);
}

static void lcd_draw_control_track_tile(void)
{
    lcd_draw_control_tile(CONTROL_LEFT_TILE_X, CONTROL_BOTTOM_TILE_Y, "TRACK",
                          s_tracker_enabled ? "ALLOW" : "LOCK",
                          s_tracker_enabled ? 0 : 255,
                          s_tracker_enabled ? 255 : 180,
                          160);
}

static void lcd_draw_control_back_tile(void)
{
    APP_LOG_ON_ERROR(lcd_fill_rect(POWER_RETURN_X + 3, POWER_RETURN_Y + 3,
                                  POWER_RETURN_W - 6, POWER_RETURN_H - 6, 0, 0, 0));
    APP_LOG_ON_ERROR(lcd_draw_box(POWER_RETURN_X, POWER_RETURN_Y, POWER_RETURN_W, POWER_RETURN_H,
                                 120, 180, 255));
    lcd_draw_text_centered(POWER_RETURN_X, 130, POWER_RETURN_W,
                           "BACK", 2, 180, 220, 255);
}

static void lcd_draw_control_dirty(void)
{
    uint8_t dirty = s_control_dirty_mask;
    s_control_dirty_mask = 0;
    if ((dirty & CONTROL_DIRTY_RELAY) != 0) {
        lcd_draw_control_relay_tile();
    }
    if ((dirty & CONTROL_DIRTY_FAN) != 0) {
        lcd_draw_control_fan_tile();
    }
    if ((dirty & CONTROL_DIRTY_TRACK) != 0) {
        lcd_draw_control_track_tile();
    }
}

static void lcd_draw_control_page(void)
{
    lcd_fill_screen(0, 0, 0);
    lcd_draw_control_relay_tile();
    lcd_draw_control_fan_tile();
    lcd_draw_control_track_tile();
    lcd_draw_control_back_tile();
    s_control_dirty_mask = 0;
}

#if APP_BOOT_SELF_CHECK_ENABLE
static void lcd_wait_boot_exit(uint32_t timeout_ms)
{
    TickType_t start = xTaskGetTickCount();
    TickType_t timeout_ticks = pdMS_TO_TICKS(timeout_ms);

    while (xTaskGetTickCount() - start < timeout_ticks) {
        touch_sample_t touch = {0};
        if (display_touch_read_sample(&touch) == ESP_OK && touch_sample_pressed(&touch)) {
            lcd_draw_text_centered(0, 294, APP_LCD_HRES, "TOUCH EXIT", 1, 180, 255, 180);
            do {
                vTaskDelay(pdMS_TO_TICKS(30));
                (void)display_touch_read_sample(&touch);
            } while (touch_sample_pressed(&touch) &&
                     xTaskGetTickCount() - start < timeout_ticks);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
}
static void lcd_draw_boot_result(int y, const char *label, bool ok, const char *detail)
{
    char line[64];
    snprintf(line, sizeof(line), "%s %s %s", label, ok ? "OK" : "FAIL",
             detail != NULL ? detail : "");
    lcd_draw_text_at(20, y, line, 2,
                     ok ? 120 : 255,
                     ok ? 255 : 80,
                     ok ? 160 : 80);
}

static void lcd_draw_boot_self_check(void)
{
    char detail[32];
    bool any_fail = false;

    APP_LOG_ON_ERROR(lcd_fill_screen(0, 0, 0));
    lcd_draw_text_centered(0, 18, APP_LCD_HRES, "BOOT CHECK", 3, 0, 255, 255);
    lcd_draw_boot_result(62, "LCD", true, "SPI OK");

    esp_err_t tca_err = app_i2c_mux_init();
    if (tca_err == ESP_OK) {
        tca_err = app_i2c_mux_select(APP_TOUCH_TCA_CHANNEL);
    }
    bool tca_ok = tca_err == ESP_OK;
    snprintf(detail, sizeof(detail), "CH%u", APP_TOUCH_TCA_CHANNEL);
    lcd_draw_boot_result(92, "TCA", tca_ok, tca_ok ? detail : "NO MUX");
    any_fail |= !tca_ok;

    touch_sample_t touch = {0};
    esp_err_t touch_err = display_touch_read_sample(&touch);
    bool touch_ok = touch_err == ESP_OK && touch.online;
    if (touch_ok) {
        snprintf(detail, sizeof(detail), "ADDR %02X", touch.i2c_addr);
    } else {
        uint8_t first_addr = 0;
        size_t found_count = 0;
        if (display_touch_scan_channel(&first_addr, &found_count) == ESP_OK) {
            snprintf(detail, sizeof(detail), "FOUND %02X", first_addr);
        } else {
            snprintf(detail, sizeof(detail), "NO DEV");
        }
    }
    lcd_draw_boot_result(122, "TOUCH", touch_ok, detail);
    any_fail |= !touch_ok;

    char time_line[16];
    esp_err_t rtc_err = timekeeper_get_time_string(time_line, sizeof(time_line));
    lcd_draw_boot_result(152, "RTC", rtc_err == ESP_OK,
                         rtc_err == ESP_OK ? time_line : "NO 68");
    any_fail |= rtc_err != ESP_OK;

    ina226_sample_t charger = {0};
    esp_err_t ina_err = ina226_monitor_read_target(INA226_TARGET_CHARGER, &charger);
    if (ina_err == ESP_OK && charger.online) {
        snprintf(detail, sizeof(detail), "CH%u %02X", charger.tca_channel, charger.addr);
    } else {
        snprintf(detail, sizeof(detail), "NO INA");
    }
    lcd_draw_boot_result(182, "INA", ina_err == ESP_OK && charger.online, detail);
    any_fail |= !(ina_err == ESP_OK && charger.online);

    if (any_fail) {
        lcd_draw_text_centered(0, 242, APP_LCD_HRES, "CHECK GPIO8/9 TCA CH7", 2, 255, 220, 120);
        lcd_draw_text_centered(0, 274, APP_LCD_HRES, "RST GPIO1 INT GPIO2", 2, 255, 220, 120);
        lcd_wait_boot_exit(10000);
    } else {
        lcd_draw_text_centered(0, 252, APP_LCD_HRES, "STARTING UI", 2, 180, 220, 255);
        lcd_wait_boot_exit(3000);
    }
}
#endif
static void display_task(void *arg)
{
    (void)arg;

    ESP_LOGI(TAG, "LCD display task started");
    actuator_init_safe();
    display_touch_boot_probe();

    esp_err_t err = lcd_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "LCD init failed: %s", esp_err_to_name(err));
        vTaskDelete(NULL);
        return;
    }

    s_backlight_on = true;
    s_wake_touch_guard = false;
    s_last_user_activity_tick = xTaskGetTickCount();
    lcd_set_backlight(true);
#if APP_BOOT_SELF_CHECK_ENABLE
    lcd_draw_boot_self_check();
#else
    ESP_LOGW(TAG, "Boot self-check disabled; starting UI directly");
    s_view = APP_VIEW_HOME;
    lcd_draw_home_page();
    s_ui_dirty = false;
    s_home_left_dirty = false;
#endif
    display_touch_calibration_run();
    (void)ina226_monitor_init();
    sample_all_ina_targets();

    sync_measurements_to_app_state();
    apply_simple_energy_policy();
    s_view = APP_VIEW_HOME;
    s_ui_dirty = false;
    lcd_draw_home_left_status();
    lcd_draw_home_right_status();
    TickType_t startup_tick = xTaskGetTickCount();
    TickType_t last_graph_sample_tick = startup_tick;
    TickType_t last_home_time_tick = 0;
    TickType_t last_environment_tick = startup_tick;
    TickType_t last_ds18b20_tick = startup_tick;

    while (true) {
        TickType_t now = xTaskGetTickCount();

        touch_sample_t touch = {0};
        (void)display_touch_read_sample(&touch);
        display_touch_log_sample(&touch);

        bool touch_pressed = touch_sample_pressed(&touch);
        if (touch_pressed) {
            s_last_user_activity_tick = now;
            if (!s_backlight_on) {
                display_backlight_wake_from_touch(now);
            }
        }

        if (s_wake_touch_guard) {
            if (!touch_pressed) {
                s_wake_touch_guard = false;
                touch_release_collector_reset();
            }
        } else {
            int touch_x = 0;
            int touch_y = 0;
            if (ui_consume_touch_press(&touch, &touch_x, &touch_y)) {
                s_last_user_activity_tick = xTaskGetTickCount();
                (void)ui_handle_touch_press(touch_x, touch_y);
            }
        }

        now = xTaskGetTickCount();
        bool graph_sample_due = now - last_graph_sample_tick >= pdMS_TO_TICKS(GRAPH_SAMPLE_PERIOD_MS);
        if (graph_sample_due) {
            sample_all_ina_targets();
            sync_measurements_to_app_state();
            apply_simple_energy_policy();
            last_graph_sample_tick = xTaskGetTickCount();
            if (s_view == APP_VIEW_INA226_DATA) {
                s_graph_dirty = true;
            }
        }

        now = xTaskGetTickCount();
        bool temp_due = now - last_ds18b20_tick >= pdMS_TO_TICKS(DS18B20_PERIOD_MS);
        if (temp_due) {
            update_internal_temperature();
            sync_measurements_to_app_state();
            apply_simple_energy_policy();
            last_ds18b20_tick = xTaskGetTickCount();
        }

        now = xTaskGetTickCount();
        bool environment_due = now - last_environment_tick >= pdMS_TO_TICKS(ENVIRONMENT_PERIOD_MS);
        if (environment_due) {
            update_environment_sensors();
            sync_measurements_to_app_state();
            tracker_update_from_light(now);
            last_environment_tick = xTaskGetTickCount();
        }

        now = xTaskGetTickCount();
        bool pzem_dirty = s_pzem_dirty;
        bool home_time_due = s_view == APP_VIEW_HOME &&
                             (last_home_time_tick == 0 ||
                              now - last_home_time_tick >= pdMS_TO_TICKS(HOME_TIME_PERIOD_MS));

        const ina226_sample_t *selected_sample =
            &s_latest_samples[ina_target_index(s_selected_ina_target)];

        display_backlight_check_idle(xTaskGetTickCount());
        if (!s_backlight_on) {
            vTaskDelay(pdMS_TO_TICKS(TOUCH_REFRESH_PERIOD_MS));
            continue;
        }

        if (s_ui_dirty) {
            if (s_view == APP_VIEW_HOME) {
                lcd_draw_home_page();
                s_home_left_dirty = false;
                last_home_time_tick = xTaskGetTickCount();
            } else if (s_view == APP_VIEW_INA226_POWER_MENU) {
                lcd_draw_power_menu_page();
            } else if (s_view == APP_VIEW_INA226_INPUT_MENU) {
                lcd_draw_input_menu_page();
            } else if (s_view == APP_VIEW_INA226_OUTPUT_MENU) {
                lcd_draw_output_menu_page();
            } else if (s_view == APP_VIEW_INA226_DATA) {
                lcd_draw_ina_data_shell();
                lcd_draw_ina_graph(selected_sample);
                s_graph_dirty = false;
            } else if (s_view == APP_VIEW_PZEM_DATA) {
                lcd_draw_pzem_shell();
                lcd_draw_pzem_data();
                s_pzem_dirty = false;
            } else if (s_view == APP_VIEW_CONTROL) {
                lcd_draw_control_page();
            }
            s_ui_dirty = false;
        } else {
            if (s_view == APP_VIEW_HOME && s_home_left_dirty) {
                lcd_draw_home_left_status();
                s_home_left_dirty = false;
            }
            if (s_view == APP_VIEW_HOME && (home_time_due || graph_sample_due ||
                                            environment_due || pzem_dirty)) {
                lcd_draw_home_right_status();
                last_home_time_tick = xTaskGetTickCount();
                if (pzem_dirty) {
                    s_pzem_dirty = false;
                }
            }
            if (s_view == APP_VIEW_CONTROL && s_control_dirty_mask != 0) {
                lcd_draw_control_dirty();
            }
            if (s_view == APP_VIEW_INA226_DATA && s_graph_dirty) {
                lcd_draw_ina_graph(selected_sample);
                s_graph_dirty = false;
            }
            if (s_view == APP_VIEW_PZEM_DATA && s_pzem_dirty) {
                lcd_draw_pzem_data();
                s_pzem_dirty = false;
            }
        }

        vTaskDelay(pdMS_TO_TICKS(TOUCH_REFRESH_PERIOD_MS));
    }
}

void display_app_start(void)
{
    BaseType_t created = xTaskCreate(display_task, "display_app", 8192, NULL, 5, NULL);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "Failed to create LCD display task");
    } else {
        ESP_LOGI(TAG, "LCD display task created");
    }

#if !APP_LCD_ONLY_TEST_MODE && APP_PZEM_ENABLE
    created = xTaskCreate(pzem_poll_task, "pzem_poll", 4096, NULL, 4, NULL);
    if (created != pdPASS) {
        ESP_LOGE(TAG, "Failed to create PZEM poll task");
    } else {
        ESP_LOGI(TAG, "PZEM poll task created");
    }
#elif !APP_LCD_ONLY_TEST_MODE
    ESP_LOGW(TAG, "PZEM poll task disabled; output monitor page stays reserved");
#endif
}

