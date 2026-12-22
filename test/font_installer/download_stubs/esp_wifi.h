#pragma once

using esp_err_t = int;
inline constexpr esp_err_t ESP_OK = 0;
enum wifi_ps_type_t { WIFI_PS_NONE, WIFI_PS_MIN_MODEM, WIFI_PS_MAX_MODEM };
inline esp_err_t esp_wifi_get_ps(wifi_ps_type_t* type) {
  *type = WIFI_PS_NONE;
  return ESP_OK;
}
inline esp_err_t esp_wifi_set_ps(wifi_ps_type_t) { return ESP_OK; }
