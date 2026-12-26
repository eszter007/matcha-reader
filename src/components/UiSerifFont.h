#pragma once

#include "fontIds.h"

// The serif face set in panels, dialogs and dictionary entries, named by its design size. Reader font
// ids are panel sizes; interface text grows with the board's UI scale, so on a scaled board each
// step is the 14pt face enlarged to 1.5 times its name (registered in setupFonts()).
namespace ui_serif {

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
constexpr int FONT_12 = 1400018;
constexpr int FONT_14 = 1400021;
constexpr int FONT_16 = 1400024;
constexpr int FONT_18 = 1400027;
#else
constexpr int FONT_12 = NOTOSERIF_12_FONT_ID;
constexpr int FONT_14 = NOTOSERIF_14_FONT_ID;
constexpr int FONT_16 = NOTOSERIF_16_FONT_ID;
constexpr int FONT_18 = NOTOSERIF_18_FONT_ID;
#endif

}  // namespace ui_serif
