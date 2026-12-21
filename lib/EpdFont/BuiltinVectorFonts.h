#pragma once

#include "VectorFontSupport.h"

#if CROSSPOINT_VECTOR_FONTS

#include <cstddef>
#include <cstdint>
#include <string_view>

// The reader families PSRAM boards carry as TrueType in flash (Latin subsets, made by
// lib/EpdFont/scripts/convert-builtin-ttf.py). The bytes are const data, read in place by
// FreeType: they take no RAM.
namespace builtin_vector_fonts {

struct StyleBytes {
  const uint8_t* data;
  uint32_t size;
};

inline constexpr const char* FAMILY_NAMES[] = {"NotoSans", "NotoSerif"};
inline constexpr size_t FAMILY_COUNT = sizeof(FAMILY_NAMES) / sizeof(FAMILY_NAMES[0]);

// The four style files of a built-in family, indexed by TtfEpdFont::Style (regular, bold, italic,
// bold-italic). Null when `name` is not a built-in family.
const StyleBytes* find(std::string_view name);

}  // namespace builtin_vector_fonts

#endif  // CROSSPOINT_VECTOR_FONTS
