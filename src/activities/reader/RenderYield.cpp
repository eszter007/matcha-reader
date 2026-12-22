#include "RenderYield.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "MappedInputManager.h"

bool RenderYield::stopFor(const uint32_t since) const {
  if (input.anyButtonDownRaw() || inputSince(since)) return true;
  // A queued render (a page turn, requestUpdateAndWait() from another task) is a pending notification of
  // the render task, which this runs on. ulTaskNotifyValueClear() with zero bits to clear only reads it;
  // xTaskNotifyAndQuery() would not: even with eNoAction it stamps the notification state.
  return ulTaskNotifyValueClear(nullptr, 0) > 0;
}

bool RenderYield::shouldStop() const { return stopFor(watchStamp); }
bool RenderYield::turnRequested() const { return stopFor(renderStamp); }
