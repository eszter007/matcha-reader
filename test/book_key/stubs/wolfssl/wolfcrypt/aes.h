#pragma once

// Stores the key as it is: these tests are about the file, not the cipher.
#include <cstdint>
#include <cstring>

inline constexpr int INVALID_DEVID = -2;
struct Aes {};
inline int wc_AesInit(Aes*, void*, int) { return 0; }
inline void wc_AesFree(Aes*) {}
inline int wc_AesGcmSetKey(Aes*, const uint8_t*, uint32_t) { return 0; }
inline int wc_AesGcmEncrypt(Aes*, uint8_t* out, const uint8_t* in, uint32_t size, const uint8_t*, uint32_t,
                            uint8_t* tag, uint32_t tagSize, const uint8_t*, uint32_t) {
  std::memcpy(out, in, size);
  std::memset(tag, 1, tagSize);
  return 0;
}
inline int wc_AesGcmDecrypt(Aes*, uint8_t* out, const uint8_t* in, uint32_t size, const uint8_t*, uint32_t,
                            const uint8_t*, uint32_t, const uint8_t*, uint32_t) {
  std::memcpy(out, in, size);
  return 0;
}
