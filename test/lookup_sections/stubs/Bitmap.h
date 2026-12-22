#pragma once

#include <HalStorage.h>

enum class BmpReaderError { Ok };

class Bitmap {
 public:
  Bitmap(HalFile&, bool) {}
  BmpReaderError parseHeaders() { return BmpReaderError::Ok; }
  void setEvenLevels(bool) {}
};
