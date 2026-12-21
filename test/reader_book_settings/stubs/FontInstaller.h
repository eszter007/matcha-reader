#pragma once

#include <cstdint>
#include <cstring>
#include <set>
#include <string>

// The families on the card and the deletion count of the real class.
namespace fake_fonts {
inline std::set<std::string> onCard;
inline uint32_t deletions = 0;
}  // namespace fake_fonts

struct FontInstaller {
  static uint32_t deletionCount() { return fake_fonts::deletions; }
  static bool isFamilyOnCard(const char* familyName) { return fake_fonts::onCard.count(familyName) > 0; }
};
