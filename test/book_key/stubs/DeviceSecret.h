#pragma once

#include <cstdint>
#include <cstring>

inline bool deviceSecret(uint8_t (&out)[32]) {
  std::memset(out, 7, sizeof(out));
  return true;
}
