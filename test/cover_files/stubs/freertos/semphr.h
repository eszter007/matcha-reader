#pragma once

struct StaticSemaphore_t {};
using SemaphoreHandle_t = StaticSemaphore_t*;
constexpr int pdTRUE = 1;
constexpr unsigned portMAX_DELAY = 0xFFFFFFFF;
inline SemaphoreHandle_t xSemaphoreCreateMutexStatic(StaticSemaphore_t* storage) { return storage; }
inline int xSemaphoreTake(SemaphoreHandle_t, unsigned) { return pdTRUE; }
inline int xSemaphoreGive(SemaphoreHandle_t) { return pdTRUE; }
