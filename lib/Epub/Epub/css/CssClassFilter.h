#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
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
    for (size_t i = 0; i < name.size(); i++) h = hashStep(h, name[i]);
    return h;
  }

  void add(const uint32_t nameHash) {
    for (const uint32_t bit : {nameHash % BITS, nameHash / BITS % BITS}) words_[bit / 32] |= 1u << (bit % 32);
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
