/*
 * Shared system state storage.
 *
 * Holds the latest power, battery, environment, actuator, and alarm data behind
 * a FreeRTOS mutex so all tasks can exchange one consistent telemetry model.
 */

#include "app_state.h"

#include "app_config.h"

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t s_state_lock;
static power_station_state_t s_state;

void app_state_init(void)
{
    s_state_lock = xSemaphoreCreateMutex();
    memset(&s_state, 0, sizeof(s_state));

    s_state.mode = APP_ENERGY_MODE_AUTO;
    s_state.battery.soc_percent = APP_BATTERY_INITIAL_SOC_PERCENT;
    s_state.battery.soh_percent = 95.0f;
    s_state.fan_pwm_percent = 0;
    s_state.remaining_runtime_h = -1.0f;
}

void app_state_get(power_station_state_t *out_state)
{
    if (out_state == NULL) {
        return;
    }

    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    *out_state = s_state;
    xSemaphoreGive(s_state_lock);
}

void app_state_set(const power_station_state_t *new_state)
{
    if (new_state == NULL) {
        return;
    }

    xSemaphoreTake(s_state_lock, portMAX_DELAY);
    s_state = *new_state;
    xSemaphoreGive(s_state_lock);
}
