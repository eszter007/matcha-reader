#pragma once

#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

// A stand-in for MD5: 32 hex digits from the bytes, the same for the same bytes.
inline std::string fakeHashHex(const std::string_view bytes) {
  uint64_t h = 1469598103934665603ull;
  for (const char c : bytes) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
  char hex[33];
  snprintf(hex, sizeof(hex), "%016llx%016llx", static_cast<unsigned long long>(h),
           static_cast<unsigned long long>(h ^ 0x9e3779b97f4a7c15ull));
  return hex;
}

inline std::string fakeBaseName(const std::string& path) {
  const size_t slash = path.find_last_of('/');
  return slash == std::string::npos ? path : path.substr(slash + 1);
}
