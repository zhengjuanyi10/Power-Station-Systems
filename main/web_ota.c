/*
 * Local web OTA implementation.
 *
 * The device creates a local SoftAP for monitoring and maintenance. The
 * browser posts the raw app binary to /ota; the handler writes it to the next
 * OTA partition and reboots after a successful update.
 */

#include "web_ota.h"

#include "app_config.h"
#include "app_log.h"
#include "app_state.h"
#include "display_app.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_log_write.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/portmacro.h"
#include "freertos/task.h"

static const char *TAG = "web_ota";

#define OTA_UPLOAD_BUFFER_SIZE 2048
#define WEB_LOG_BUFFER_SIZE 8192
#define WEB_LOG_LINE_SIZE 384
#define WEB_JSON_BUFFER_SIZE 7168
static bool s_web_ota_started;
static httpd_handle_t s_http_server;
static char s_log_buffer[WEB_LOG_BUFFER_SIZE];
static size_t s_log_write_pos;
static bool s_log_wrapped;
static bool s_log_capture_started;
static vprintf_like_t s_original_vprintf;
static portMUX_TYPE s_log_lock = portMUX_INITIALIZER_UNLOCKED;

extern const uint8_t web_index_html_start[] asm("_binary_index_html_start");
extern const uint8_t web_index_html_end[] asm("_binary_index_html_end");

static const char *json_bool(bool value)
{
    return value ? "true" : "false";
}

static const char *energy_mode_name(app_energy_mode_t mode)
{
    switch (mode) {
    case APP_ENERGY_MODE_SOLAR_PRIORITY:
        return "solar_priority";
    case APP_ENERGY_MODE_BATTERY_PROTECT:
        return "battery_protect";
    case APP_ENERGY_MODE_MANUAL:
        return "manual";
    case APP_ENERGY_MODE_AUTO:
    default:
        return "auto";
    }
}

static void log_ring_write(const char *text, size_t len)
{
    if (text == NULL || len == 0) {
        return;
    }
    if (len > WEB_LOG_BUFFER_SIZE) {
        text += len - WEB_LOG_BUFFER_SIZE;
        len = WEB_LOG_BUFFER_SIZE;
    }

    portENTER_CRITICAL(&s_log_lock);
    for (size_t i = 0; i < len; i++) {
        s_log_buffer[s_log_write_pos] = text[i];
        s_log_write_pos = (s_log_write_pos + 1) % WEB_LOG_BUFFER_SIZE;
        if (s_log_write_pos == 0) {
            s_log_wrapped = true;
        }
    }
    portEXIT_CRITICAL(&s_log_lock);
}

static int web_ota_log_vprintf(const char *fmt, va_list args)
{
    va_list copy;
    va_copy(copy, args);
    int ret = s_original_vprintf != NULL ? s_original_vprintf(fmt, args) : vprintf(fmt, args);

    char line[WEB_LOG_LINE_SIZE];
    int len = vsnprintf(line, sizeof(line), fmt, copy);
    va_end(copy);
    if (len > 0) {
        if (len >= (int)sizeof(line)) {
            len = sizeof(line) - 1;
            line[len] = '\n';
        }
        log_ring_write(line, (size_t)len);
    }
    return ret;
}

static void start_log_capture(void)
{
    if (s_log_capture_started) {
        return;
    }
    s_original_vprintf = esp_log_set_vprintf(web_ota_log_vprintf);
    s_log_capture_started = true;
}

static esp_err_t logs_get_handler(httpd_req_t *req)
{
    char *snapshot = calloc(1, WEB_LOG_BUFFER_SIZE + 1);
    if (snapshot == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory for logs");
        return ESP_FAIL;
    }

    size_t len = 0;
    portENTER_CRITICAL(&s_log_lock);
    if (s_log_wrapped) {
        size_t tail_len = WEB_LOG_BUFFER_SIZE - s_log_write_pos;
        memcpy(snapshot, &s_log_buffer[s_log_write_pos], tail_len);
        memcpy(snapshot + tail_len, s_log_buffer, s_log_write_pos);
        len = WEB_LOG_BUFFER_SIZE;
    } else {
        memcpy(snapshot, s_log_buffer, s_log_write_pos);
        len = s_log_write_pos;
    }
    portEXIT_CRITICAL(&s_log_lock);

    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, snapshot, len);
    free(snapshot);
    return err;
}

static esp_err_t api_status_get_handler(httpd_req_t *req)
{
    power_station_state_t state;
    app_state_get(&state);

    const esp_app_desc_t *app = esp_app_get_description();
    char *json = malloc(WEB_JSON_BUFFER_SIZE);
    if (json == NULL) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No memory for status");
        return ESP_FAIL;
    }

#if APP_PZEM_ENABLE
    const char *pzem_reserved = "false";
#else
    const char *pzem_reserved = "true";
#endif

    int written = snprintf(
        json, WEB_JSON_BUFFER_SIZE,
        "{"
        "\"project\":\"%s\","
        "\"version\":\"%s\","
        "\"uptime_ms\":%llu,"
        "\"pzem_reserved\":%s,"
        "\"output_monitor_source\":\"%s\","
        "\"mode\":\"%s\","
        "\"alarm_flags\":%lu,"
        "\"output_power_w\":%.3f,"
        "\"remaining_runtime_h\":%.3f,"
        "\"controls\":{"
            "\"output_220v_connected\":%s,"
            "\"fan_on\":%s,"
            "\"fan_manual_on\":%s,"
            "\"fan_auto_on\":%s,"
            "\"fan_pwm_percent\":%u,"
            "\"tracker_enabled\":%s,"
            "\"smart_output_cutoff\":%s"
        "},"
        "\"battery\":{"
            "\"soc_percent\":%.3f,"
            "\"soh_percent\":%.3f,"
            "\"capacity_wh\":%.3f,"
            "\"voltage_v\":%.3f,"
            "\"current_a\":%.3f,"
            "\"temperature_c\":%.3f,"
            "\"charging\":%s"
        "},"
        "\"channels\":{"
            "\"charger\":{\"online\":%s,\"voltage_v\":%.3f,\"current_a\":%.3f,\"power_w\":%.3f},"
            "\"solar\":{\"online\":%s,\"voltage_v\":%.3f,\"current_a\":%.3f,\"power_w\":%.3f},"
            "\"module\":{\"online\":%s,\"voltage_v\":%.3f,\"current_a\":%.3f,\"power_w\":%.3f},"
            "\"soil\":{\"online\":%s,\"voltage_v\":%.3f,\"current_a\":%.3f,\"power_w\":%.3f}"
        "},"
        "\"external_power\":{"
            "\"online\":%s,"
            "\"voltage_v\":%.3f,"
            "\"current_a\":%.3f,"
            "\"power_w\":%.3f,"
            "\"energy_kwh\":%.5f,"
            "\"frequency_hz\":%.3f,"
            "\"power_factor\":%.3f"
        "},"
        "\"environment\":{"
            "\"ambient_online\":%s,"
            "\"ambient_temp_c\":%.3f,"
            "\"ambient_humidity_percent\":%.3f,"
            "\"ambient_pressure_hpa\":%.3f,"
            "\"internal_temp_online\":%s,"
            "\"internal_temp_c\":%.3f,"
            "\"illuminance_online\":%s,"
            "\"illuminance_lux\":%.3f,"
            "\"illuminance_1_online\":%s,"
            "\"illuminance_1_lux\":%.3f,"
            "\"illuminance_2_online\":%s,"
            "\"illuminance_2_lux\":%.3f"
        "}"
        "}",
        app->project_name,
        app->version,
        (unsigned long long)(esp_timer_get_time() / 1000ULL),
        pzem_reserved,
#if APP_PZEM_ENABLE
        "pzem",
#else
        "ina226",
#endif
        energy_mode_name(state.mode),
        (unsigned long)state.alarm_flags,
        state.output_power_w,
        state.remaining_runtime_h,
        json_bool(state.output_220v_connected),
        json_bool(state.fan_on),
        json_bool(state.fan_manual_on),
        json_bool(state.fan_auto_on),
        (unsigned)state.fan_pwm_percent,
        json_bool(state.tracker_enabled),
        json_bool(state.smart_output_cutoff),
        state.battery.soc_percent,
        state.battery.soh_percent,
        APP_BATTERY_CAPACITY_WH,
        state.battery.voltage_v,
        state.battery.current_a,
        state.battery.temperature_c,
        json_bool(state.battery.charging),
        json_bool(state.charger_input.online),
        state.charger_input.voltage_v,
        state.charger_input.current_a,
        state.charger_input.power_w,
        json_bool(state.solar_input.online),
        state.solar_input.voltage_v,
        state.solar_input.current_a,
        state.solar_input.power_w,
        json_bool(state.battery_supply.online),
        state.battery_supply.voltage_v,
        state.battery_supply.current_a,
        state.battery_supply.power_w,
        json_bool(state.soil_input.online),
        state.soil_input.voltage_v,
        state.soil_input.current_a,
        state.soil_input.power_w,
        json_bool(state.external_power.online),
        state.external_power.voltage_v,
        state.external_power.current_a,
        state.external_power.power_w,
        state.external_power.energy_kwh,
        state.external_power.frequency_hz,
        state.external_power.power_factor,
        json_bool(state.environment.ambient_online),
        state.environment.ambient_temp_c,
        state.environment.ambient_humidity_percent,
        state.environment.ambient_pressure_hpa,
        json_bool(state.environment.internal_temp_online),
        state.environment.internal_temp_c,
        json_bool(state.environment.illuminance_online),
        state.environment.illuminance_lux,
        json_bool(state.environment.illuminance_1_online),
        state.environment.illuminance_1_lux,
        json_bool(state.environment.illuminance_2_online),
        state.environment.illuminance_2_lux);

    if (written < 0 || written >= WEB_JSON_BUFFER_SIZE) {
        free(json);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Status JSON too large");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t err = httpd_resp_send(req, json, written);
    free(json);
    return err;
}

static esp_err_t index_get_handler(httpd_req_t *req)
{
    const size_t html_len = (size_t)(web_index_html_end - web_index_html_start);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, (const char *)web_index_html_start, html_len);
}

static bool parse_control_bool(const char *value, bool *out)
{
    if (value == NULL || out == NULL) {
        return false;
    }
    if (strcmp(value, "1") == 0 || strcmp(value, "true") == 0 ||
        strcmp(value, "on") == 0) {
        *out = true;
        return true;
    }
    if (strcmp(value, "0") == 0 || strcmp(value, "false") == 0 ||
        strcmp(value, "off") == 0) {
        *out = false;
        return true;
    }
    return false;
}

static esp_err_t api_control_post_handler(httpd_req_t *req)
{
    char query[160] = {0};
    char value[16] = {0};
    bool parsed = false;
    bool bool_value = false;

    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing control query");
        return ESP_FAIL;
    }

    if (httpd_query_key_value(query, "output", value, sizeof(value)) == ESP_OK &&
        parse_control_bool(value, &bool_value)) {
        display_app_set_220v_output_connected(bool_value);
        parsed = true;
        ESP_LOGW(TAG, "Web control: 220V output %s", bool_value ? "connected" : "disconnected");
    }
    if (httpd_query_key_value(query, "fan", value, sizeof(value)) == ESP_OK &&
        parse_control_bool(value, &bool_value)) {
        display_app_set_fan_manual(bool_value);
        parsed = true;
        ESP_LOGW(TAG, "Web control: fan manual %s", bool_value ? "on" : "off");
    }
    if (httpd_query_key_value(query, "tracker", value, sizeof(value)) == ESP_OK &&
        parse_control_bool(value, &bool_value)) {
        display_app_set_tracker_enabled(bool_value);
        parsed = true;
        ESP_LOGW(TAG, "Web control: tracker %s", bool_value ? "enabled" : "disabled");
    }

    if (!parsed) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "No valid control value");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t ota_post_handler(httpd_req_t *req)
{
    const esp_partition_t *update_partition = esp_ota_get_next_update_partition(NULL);
    if (update_partition == NULL) {
        ESP_LOGE(TAG, "No OTA update partition available");
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "No OTA partition");
        return ESP_FAIL;
    }

    if (req->content_len <= 0 || req->content_len > update_partition->size) {
        ESP_LOGE(TAG, "Invalid OTA image size: %d, partition size: %lu",
                 req->content_len, (unsigned long)update_partition->size);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid image size");
        return ESP_FAIL;
    }

    ESP_LOGW(TAG, "OTA upload starts: %d bytes -> %s at 0x%08lx",
             req->content_len, update_partition->label,
             (unsigned long)update_partition->address);

    esp_ota_handle_t ota_handle = 0;
    esp_err_t err = esp_ota_begin(update_partition, req->content_len, &ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA begin failed");
        return ESP_FAIL;
    }

    char buffer[OTA_UPLOAD_BUFFER_SIZE];
    int remaining = req->content_len;
    while (remaining > 0) {
        int received = httpd_req_recv(req, buffer,
                                      remaining > OTA_UPLOAD_BUFFER_SIZE ?
                                      OTA_UPLOAD_BUFFER_SIZE : remaining);
        if (received == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (received <= 0) {
            ESP_LOGE(TAG, "OTA upload receive failed: %d", received);
            esp_ota_abort(ota_handle);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Upload receive failed");
            return ESP_FAIL;
        }

        err = esp_ota_write(ota_handle, buffer, received);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed: %s", esp_err_to_name(err));
            esp_ota_abort(ota_handle);
            httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA write failed");
            return ESP_FAIL;
        }
        remaining -= received;
    }

    err = esp_ota_end(ota_handle);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OTA image invalid");
        return ESP_FAIL;
    }

    err = esp_ota_set_boot_partition(update_partition);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(err));
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Set boot partition failed");
        return ESP_FAIL;
    }

    ESP_LOGW(TAG, "OTA update complete, rebooting into %s", update_partition->label);
    httpd_resp_sendstr(req, "OTA complete. Device will reboot.");
    vTaskDelay(pdMS_TO_TICKS(1200));
    esp_restart();
    return ESP_OK;
}

static esp_err_t start_http_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.recv_wait_timeout = 15;
    config.send_wait_timeout = 15;
    config.lru_purge_enable = true;

    ESP_RETURN_ON_ERROR(httpd_start(&s_http_server, &config), TAG,
                        "HTTP server start failed");

    httpd_uri_t index_uri = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = index_get_handler,
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_http_server, &index_uri), TAG,
                        "register index handler failed");

    httpd_uri_t api_status_uri = {
        .uri = "/api/status",
        .method = HTTP_GET,
        .handler = api_status_get_handler,
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_http_server, &api_status_uri), TAG,
                        "register status api handler failed");

    httpd_uri_t api_control_uri = {
        .uri = "/api/control",
        .method = HTTP_POST,
        .handler = api_control_post_handler,
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_http_server, &api_control_uri), TAG,
                        "register control api handler failed");

    httpd_uri_t logs_uri = {
        .uri = "/logs",
        .method = HTTP_GET,
        .handler = logs_get_handler,
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_http_server, &logs_uri), TAG,
                        "register logs handler failed");

    httpd_uri_t ota_uri = {
        .uri = "/ota",
        .method = HTTP_POST,
        .handler = ota_post_handler,
    };
    ESP_RETURN_ON_ERROR(httpd_register_uri_handler(s_http_server, &ota_uri), TAG,
                        "register ota handler failed");
    return ESP_OK;
}

static esp_err_t start_wifi_network(void)
{
    esp_err_t err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_RETURN_ON_ERROR(err, TAG, "esp_netif_init failed");
    }

    err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_RETURN_ON_ERROR(err, TAG, "event loop init failed");
    }

    esp_netif_t *ap_netif = esp_netif_create_default_wifi_ap();
    if (ap_netif == NULL) {
        ESP_LOGE(TAG, "create default Wi-Fi AP netif failed");
        return ESP_FAIL;
    }

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_RETURN_ON_ERROR(esp_wifi_init(&cfg), TAG, "wifi init failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_storage(WIFI_STORAGE_RAM), TAG, "wifi storage failed");
    ESP_RETURN_ON_ERROR(esp_wifi_set_mode(WIFI_MODE_AP), TAG, "set Wi-Fi mode failed");

    wifi_config_t ap_config = {0};
    strlcpy((char *)ap_config.ap.ssid, APP_WEB_OTA_AP_SSID,
            sizeof(ap_config.ap.ssid));
    strlcpy((char *)ap_config.ap.password, APP_WEB_OTA_AP_PASSWORD,
            sizeof(ap_config.ap.password));
    ap_config.ap.ssid_len = strlen(APP_WEB_OTA_AP_SSID);
    ap_config.ap.channel = APP_WEB_OTA_AP_CHANNEL;
    ap_config.ap.max_connection = APP_WEB_OTA_AP_MAX_CONN;
    ap_config.ap.authmode = strlen(APP_WEB_OTA_AP_PASSWORD) == 0 ?
                            WIFI_AUTH_OPEN : WIFI_AUTH_WPA2_PSK;
    ap_config.ap.pmf_cfg.required = false;

    ESP_RETURN_ON_ERROR(esp_wifi_set_config(WIFI_IF_AP, &ap_config), TAG,
                        "set AP config failed");

    ESP_RETURN_ON_ERROR(esp_wifi_start(), TAG, "wifi start failed");
    ESP_LOGW(TAG, "Local AP started: SSID=%s url=http://192.168.4.1",
             APP_WEB_OTA_AP_SSID);
    return ESP_OK;
}

static void web_ota_task(void *arg)
{
    (void)arg;
    vTaskDelay(pdMS_TO_TICKS(APP_WEB_OTA_START_DELAY_MS));

    esp_ota_mark_app_valid_cancel_rollback();

    esp_err_t err = start_wifi_network();
    if (err == ESP_OK) {
        err = start_http_server();
    }
    if (err == ESP_OK) {
        const esp_partition_t *running = esp_ota_get_running_partition();
        ESP_LOGW(TAG, "Web monitor ready at http://192.168.4.1, running partition=%s",
                 running != NULL ? running->label : "unknown");
    } else {
        ESP_LOGE(TAG, "Web OTA unavailable: %s", esp_err_to_name(err));
    }

    vTaskDelete(NULL);
}

esp_err_t web_ota_start(void)
{
    if (s_web_ota_started) {
        return ESP_OK;
    }
    s_web_ota_started = true;
    start_log_capture();

    BaseType_t ok = xTaskCreate(web_ota_task, "web_ota", 8192, NULL, 3, NULL);
    if (ok != pdPASS) {
        s_web_ota_started = false;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "Web OTA task scheduled");
    return ESP_OK;
}
