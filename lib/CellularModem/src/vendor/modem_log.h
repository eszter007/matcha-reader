#pragma once

// Sends the vendor driver's ESP_LOG output to the firmware's serial log.
#include <Logging.h>
#include <esp_log.h>

#undef ESP_LOGE
#undef ESP_LOGW
#undef ESP_LOGI
#undef ESP_LOGD
#define ESP_LOGE(tag, format, ...) LOG_ERR(tag, format, ##__VA_ARGS__)
#define ESP_LOGW(tag, format, ...) LOG_INF(tag, format, ##__VA_ARGS__)
#define ESP_LOGI(tag, format, ...) LOG_INF(tag, format, ##__VA_ARGS__)
#define ESP_LOGD(tag, format, ...) LOG_DBG(tag, format, ##__VA_ARGS__)
