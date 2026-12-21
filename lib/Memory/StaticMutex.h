#pragma once

// A mutex for a file-scope or function-local static: a FreeRTOS mutex in static storage, so it
// allocates no heap. Use it with std::lock_guard. See "Mutexes in Objects That Come and Go" in
// .agents/rules/coding-standards.md.
#if __has_include(<freertos/semphr.h>)
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

class StaticMutex {
 public:
  StaticMutex() : handle(xSemaphoreCreateMutexStatic(&storage)) {}
  StaticMutex(const StaticMutex&) = delete;
  StaticMutex& operator=(const StaticMutex&) = delete;

  void lock() { xSemaphoreTake(handle, portMAX_DELAY); }
  void unlock() { xSemaphoreGive(handle); }

 private:
  StaticSemaphore_t storage;
  SemaphoreHandle_t handle;
};
#else
// Host tests: no FreeRTOS, and no leak to avoid.
#include <mutex>

class StaticMutex {
 public:
  void lock() { mutex.lock(); }
  void unlock() { mutex.unlock(); }

 private:
  std::mutex mutex;
};
#endif
