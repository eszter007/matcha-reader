#include "BuiltinVectorFonts.h"

#if CROSSPOINT_VECTOR_FONTS

#include "builtinFonts/vector/notosans_bold_ttf.h"
#include "builtinFonts/vector/notosans_bolditalic_ttf.h"
#include "builtinFonts/vector/notosans_italic_ttf.h"
#include "builtinFonts/vector/notosans_regular_ttf.h"
#include "builtinFonts/vector/notoserif_bold_ttf.h"
#include "builtinFonts/vector/notoserif_bolditalic_ttf.h"
#include "builtinFonts/vector/notoserif_italic_ttf.h"
#include "builtinFonts/vector/notoserif_regular_ttf.h"

namespace builtin_vector_fonts {
namespace {
constexpr StyleBytes NOTO_SANS[] = {{notosans_regular_ttf, sizeof(notosans_regular_ttf)},
                                    {notosans_bold_ttf, sizeof(notosans_bold_ttf)},
                                    {notosans_italic_ttf, sizeof(notosans_italic_ttf)},
                                    {notosans_bolditalic_ttf, sizeof(notosans_bolditalic_ttf)}};
constexpr StyleBytes NOTO_SERIF[] = {{notoserif_regular_ttf, sizeof(notoserif_regular_ttf)},
                                     {notoserif_bold_ttf, sizeof(notoserif_bold_ttf)},
                                     {notoserif_italic_ttf, sizeof(notoserif_italic_ttf)},
                                     {notoserif_bolditalic_ttf, sizeof(notoserif_bolditalic_ttf)}};
constexpr const StyleBytes* FAMILY_STYLES[] = {NOTO_SANS, NOTO_SERIF};
static_assert(sizeof(FAMILY_STYLES) / sizeof(FAMILY_STYLES[0]) == FAMILY_COUNT, "one style set per family name");
}  // namespace

const StyleBytes* find(const std::string_view name) {
  for (size_t i = 0; i < FAMILY_COUNT; i++) {
    if (name == FAMILY_NAMES[i]) return FAMILY_STYLES[i];
  }
  return nullptr;
}

}  // namespace builtin_vector_fonts

#endif  // CROSSPOINT_VECTOR_FONTS
