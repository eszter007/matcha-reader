#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

#include "FakeHash.h"

class MD5Builder {
  std::string bytes;
  std::string hex;

 public:
  void begin() { bytes.clear(); }
  void add(const uint8_t* data, const size_t size) { bytes.append(reinterpret_cast<const char*>(data), size); }
  void calculate() { hex = fakeHashHex(bytes); }
  std::string toString() const { return hex; }
};
