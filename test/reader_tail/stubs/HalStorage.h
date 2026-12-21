#pragma once

#include "FakeReader.h"

struct HalFile {
  size_t write(const uint8_t*, const size_t size) { return size; }
  int read(uint8_t*, const size_t size) { return static_cast<int>(size); }
};
struct FakeStorage {
  bool openFileForWrite(const char*, const char*, HalFile&) { return fake.stashWorks; }
  bool openFileForRead(const char*, const char*, HalFile&) { return fake.stashWorks; }
};
inline FakeStorage Storage;
