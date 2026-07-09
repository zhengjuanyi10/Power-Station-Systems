/*
 * Initializes and reads the PZEM/RS485 external power meter.
 */

#pragma once

#include "app_state.h"
#include "esp_err.h"

typedef struct {
    bool initialized;
    bool online;
    esp_err_t last_error;
    uint8_t active_addr;
    uint8_t last_addr;
    uint8_t last_func;
    uint16_t last_reg;
    uint16_t last_count;
    int last_rx_bytes;
    int expected_rx_bytes;
    int rx_idle_level;
    bool rx_low_seen;
    char transport[16];
    char direction[16];
    char rx_hex[64];
} pzem_meter_diag_t;

esp_err_t pzem_meter_init(void);
esp_err_t pzem_meter_read(app_external_power_state_t *state);
void pzem_meter_get_diagnostic(pzem_meter_diag_t *diag);
