#pragma once

#include "FakeReader.h"

class MappedInputManager {
 public:
  bool anyButtonDownRaw() const { return fake.buttonDown; }
};
