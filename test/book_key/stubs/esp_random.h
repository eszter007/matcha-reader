#pragma once

#include <cstddef>
#include <cstring>

inline void esp_fill_random(void* out, const size_t size) { std::memset(out, 9, size); }
