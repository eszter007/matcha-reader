#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

// Defined in the test. A refusal made here holds under every optimizer: a compiler may leave out a
// replaced operator new when only the null check uses its result.
uint8_t* allocateBytes(size_t size);

template <typename T>
  requires std::is_same_v<T, uint8_t[]>
std::unique_ptr<T> makeUniqueNoThrow(const size_t count) {
  return std::unique_ptr<T>(allocateBytes(count));
}
