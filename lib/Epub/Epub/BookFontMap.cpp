#include "BookFontMap.h"

#include "css/CssStyle.h"

namespace bookfonts {
namespace {
uint16_t keys[MAX_FAMILIES] = {};
int ids[MAX_FAMILIES] = {};
size_t familyCount = 0;
int sansId = 0;

// The two keys name the same family; whether each list falls back to sans-serif is left out.
bool sameFamily(const uint16_t a, const uint16_t b) {
  constexpr auto NAME_BITS = static_cast<uint16_t>(~CSS_FONT_SANS_BIT);
  return (a & NAME_BITS) != 0 && (a & NAME_BITS) == (b & NAME_BITS);
}
}  // namespace

void setFamilies(const uint16_t* familyKeys, const int* fontIds, const size_t count) {
  familyCount = 0;
  for (size_t i = 0; i < count && i < MAX_FAMILIES; ++i) {
    keys[i] = familyKeys[i];
    ids[i] = fontIds[i];
    familyCount = i + 1;
  }
}

void setSansFont(const int fontId) { sansId = fontId; }
int sansFont() { return sansId; }

int fontIdForFamily(const uint16_t familyKey) { return fontIdForSlot(slotForFamily(familyKey)); }

bool isBookFont(const int fontId) { return slotForFontId(fontId) != 0; }

uint8_t slotForFamily(const uint16_t familyKey) {
  if (familyCount == 0 && sansId == 0) return 0;  // nothing loaded: every family is the reader font, as unset
  for (size_t i = 0; i < familyCount; ++i) {
    if (sameFamily(keys[i], familyKey)) return static_cast<uint8_t>(i + 1);
  }
  if (sansId != 0 && (familyKey & CSS_FONT_SANS_BIT) != 0) return SANS_SLOT;
  return READER_SLOT;
}

uint8_t slotForFontId(const int fontId) {
  if (fontId == 0) return 0;
  for (size_t i = 0; i < familyCount; ++i) {
    if (ids[i] == fontId) return static_cast<uint8_t>(i + 1);
  }
  return fontId == sansId ? SANS_SLOT : 0;
}

int fontIdForSlot(const uint8_t slot) {
  if (slot == SANS_SLOT) return sansId;
  return slot >= 1 && slot <= familyCount ? ids[slot - 1] : 0;
}

}  // namespace bookfonts
