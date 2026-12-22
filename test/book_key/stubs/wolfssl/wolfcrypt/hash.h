#pragma once

#include <cstdint>
#include <cstring>

inline int wc_Sha256Hash(const uint8_t* data, uint32_t, uint8_t* out) {
  std::memcpy(out, data, 32);
  return 0;
}
