/*
 * Energy management policy task.
 *
 * Reads the shared state and derives operating mode, fan duty, and alarm flags
 * from battery level, temperature, solar strength, and external power status.
 */

#include "energy_manager.h"

#include "app_config.h"
#include "app_state.h"

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static void energy_manager_task(void *arg)
{
    (void)arg;

    while (true) {
        power_station_state_t state;
        app_state_get(&state);

        state.alarm_flags = APP_ALARM_NONE;

        if (state.battery.soc_percent < 20.0f) {
            state.alarm_flags |= APP_ALARM_BATTERY_LOW;
            state.mode = APP_ENERGY_MODE_BATTERY_PROTECT;
        } else if (state.mode == APP_ENERGY_MODE_BATTERY_PROTECT && state.battery.soc_percent > 35.0f) {
            state.mode = APP_ENERGY_MODE_AUTO;
        }

        if (state.environment.internal_temp_c > 55.0f) {
            state.alarm_flags |= APP_ALARM_INTERNAL_OVER_TEMP;
            state.fan_on = true;
            state.fan_pwm_percent = 100;
        } else if (state.environment.internal_temp_c > 42.0f) {
            state.fan_on = true;
            state.fan_pwm_percent = 70;
        } else if (state.environment.internal_temp_c > 35.0f) {
            state.fan_on = true;
            state.fan_pwm_percent = 35;
        } else {
            state.fan_on = false;
            state.fan_pwm_percent = 0;
        }

        if (state.environment.illuminance_lux < 15000.0f && state.solar_input.power_w < 5.0f) {
            state.alarm_flags |= APP_ALARM_SOLAR_WEAK;
        }

#if APP_PZEM_ENABLE
        if (!state.external_power.online) {
            state.alarm_flags |= APP_ALARM_EXTERNAL_POWER_FAULT;
        }
#endif

        app_state_set(&state);
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

void energy_manager_start(void)
{
    xTaskCreate(energy_manager_task, "energy_manager", 4096, NULL, 6, NULL);
}
