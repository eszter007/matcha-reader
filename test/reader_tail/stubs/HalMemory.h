#pragma once

#include "FakeReader.h"

struct HalMemory {
  static bool hasPsram() { return fake.psram; }
};
