/*
 * Shared non-fatal error logging helpers.
 *
 * Use APP_LOG_ON_ERROR() when bring-up code should record a failed operation
 * but keep the local UI and background tasks alive.
 */

#pragma once

#include "esp_err.h"
#include "esp_log.h"

#define APP_LOG_ON_ERROR(expr) do {                                           \
        esp_err_t app_log_err__ = (expr);                                     \
        if (app_log_err__ != ESP_OK) {                                        \
            ESP_LOGE(TAG, "%s failed at %s:%d: %s",                          \
                     #expr, __FILE__, __LINE__, esp_err_to_name(app_log_err__)); \
        }                                                                     \
    } while (0)
