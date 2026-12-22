#pragma once

#include <cstddef>
#include <cstdint>
#include <string_view>

// The class names one chapter uses, in 512 bytes however many there are (a Bloom filter). mayContain() is true for
// every name added. It can also be true for another name: the caller then keeps a CSS rule that matches nothing.
class CssClassFilter {
 public:
  // FNV-1a over a name, one character at a time. Case is ignored, as in the CSS rules.
  static constexpr uint32_t HASH_START = 2166136261u;
  static constexpr uint32_t hashStep(const uint32_t hash, const char c) {
    const auto lower = static_cast<unsigned char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return (hash ^ lower) * 16777619u;
  }
  static constexpr uint32_t hash(const std::string_view name) {
    uint32_t h = HASH_START;
    // cppcheck-suppress useStlAlgorithm ; <numeric> does not build in tests that define class as struct
    for (size_t i = 0; i < name.size(); i++) h = hashStep(h, name[i]);
    return h;
  }

  // Whether the name was not in the filter yet.
  bool add(const uint32_t nameHash) {
    const uint32_t first = nameHash % BITS;
    const uint32_t second = nameHash / BITS % BITS;
    if (isSet(first) && isSet(second)) return false;
    words_[first / 32] |= 1u << (first % 32);
    words_[second / 32] |= 1u << (second % 32);
    return true;
  }
  [[nodiscard]] bool mayContain(const std::string_view name) const {
    const uint32_t h = hash(name);
    return isSet(h % BITS) && isSet(h / BITS % BITS);
  }

 private:
  static constexpr uint32_t BITS = 4096;
  [[nodiscard]] bool isSet(const uint32_t bit) const { return (words_[bit / 32] >> (bit % 32) & 1u) != 0; }
  uint32_t words_[BITS / 32] = {};
};
