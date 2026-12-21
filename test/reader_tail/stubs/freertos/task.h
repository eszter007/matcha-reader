#pragma once

#include "FakeReader.h"

inline uint32_t ulTaskNotifyValueClear(void*, uint32_t) { return static_cast<uint32_t>(fake.queuedRenders); }
