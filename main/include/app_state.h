/*
 * Shared telemetry data model.
 *
 * Defines the system state structure used by sensors, control logic, display,
 * and cloud tasks.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#define APP_ALARM_NONE 0u
#define APP_ALARM_BATTERY_LOW (1u << 0)
#define APP_ALARM_INTERNAL_OVER_TEMP (1u << 1)
#define APP_ALARM_SOLAR_WEAK (1u << 2)
#define APP_ALARM_EXTERNAL_POWER_FAULT (1u << 3)

typedef enum {
    APP_ENERGY_MODE_AUTO = 0,
    APP_ENERGY_MODE_SOLAR_PRIORITY,
    APP_ENERGY_MODE_BATTERY_PROTECT,
    APP_ENERGY_MODE_MANUAL,
} app_energy_mode_t;

typedef struct {
    float voltage_v;
    float current_a;
    float power_w;
    bool online;
} app_power_channel_t;

typedef struct {
    float voltage_v;
    float current_a;
    float power_w;
    float energy_kwh;
    float frequency_hz;
    float power_factor;
    bool online;
} app_external_power_state_t;

typedef struct {
    float soc_percent;
    float soh_percent;
    float voltage_v;
    float current_a;
    float temperature_c;
    bool charging;
} app_battery_state_t;

typedef struct {
    float ambient_temp_c;
    float ambient_humidity_percent;
    float ambient_pressure_hpa;
    bool ambient_online;
    float internal_temp_c;
    bool internal_temp_online;
    float illuminance_lux;
    bool illuminance_online;
    float illuminance_1_lux;
    bool illuminance_1_online;
    float illuminance_2_lux;
    bool illuminance_2_online;
} app_environment_state_t;

typedef struct {
    uint64_t timestamp_ms;
    app_energy_mode_t mode;
    uint32_t alarm_flags;
    bool fan_on;
    bool fan_manual_on;
    bool fan_auto_on;
    uint8_t fan_pwm_percent;
    bool output_220v_connected;
    bool tracker_enabled;
    bool smart_output_cutoff;
    float output_power_w;
    float remaining_runtime_h;

    app_power_channel_t solar_input;
    app_power_channel_t battery_supply;
    app_power_channel_t charger_input;
    app_power_channel_t soil_input;
    app_external_power_state_t external_power;
    app_battery_state_t battery;
    app_environment_state_t environment;
} power_station_state_t;

void app_state_init(void);
void app_state_get(power_station_state_t *out_state);
void app_state_set(const power_station_state_t *new_state);
