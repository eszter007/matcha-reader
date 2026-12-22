#pragma once

#include <cstdint>
#include <cstring>
#include <set>
#include <string>

// The families on the card and the deletion count of the real class.
namespace fake_fonts {
inline std::set<std::string> onCard;
inline uint32_t deletions = 0;
inline bool cardReads = true;
}  // namespace fake_fonts

struct FontInstaller {
  static uint32_t deletionCount() { return fake_fonts::deletions; }
  enum class OnCard { Present, Missing, Unknown };
  static OnCard familyOnCard(const char* familyName) {
    if (fake_fonts::onCard.count(familyName) > 0) return OnCard::Present;
    return fake_fonts::cardReads ? OnCard::Missing : OnCard::Unknown;
  }
};
