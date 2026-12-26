#include "FontSetup.h"

#include <EpdFont.h>
#include <EpdFontFamily.h>
#include <GfxRenderer.h>
#ifdef CROSSPOINT_PACKED_BUILTIN_FONTS
#include <BuiltinFontsShared.generated.h>
#else
// Builds and runs, but without the shared tables and compact glyph records.
#warning "share_builtin_tables.py did not run; built-in fonts are unpacked and use more flash"
#include <builtinFonts/all.h>
#endif

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
#include <builtinFonts/ubuntu_12_regular_2bit.h>
#include <builtinFonts/ubuntu_15_bold_2bit.h>
#include <builtinFonts/ubuntu_15_regular_2bit.h>
#include <builtinFonts/ubuntu_18_bold_2bit.h>
#include <builtinFonts/ubuntu_18_regular_2bit.h>
#endif

#include <utility>

#include "SdCardFontSystem.h"
#include "components/UiSerifFont.h"
#include "components/icons/hiResIcons.h"
#include "fontIds.h"

EpdFont notoserif14RegularFont(&notoserif_14_regular);
EpdFont notoserif14BoldFont(&notoserif_14_bold);
EpdFont notoserif14ItalicFont(&notoserif_14_italic);
EpdFont notoserif14BoldItalicFont(&notoserif_14_bolditalic);
EpdFontFamily notoserif14FontFamily(14, &notoserif14RegularFont, &notoserif14BoldFont, &notoserif14ItalicFont,
                                    &notoserif14BoldItalicFont);
#ifndef OMIT_FONTS
EpdFont notoserif12RegularFont(&notoserif_12_regular);
EpdFont notoserif12BoldFont(&notoserif_12_bold);
EpdFont notoserif12ItalicFont(&notoserif_12_italic);
EpdFont notoserif12BoldItalicFont(&notoserif_12_bolditalic);
EpdFontFamily notoserif12FontFamily(12, &notoserif12RegularFont, &notoserif12BoldFont, &notoserif12ItalicFont,
                                    &notoserif12BoldItalicFont);
// No 16 or 18pt faces are compiled in: those sizes draw the 14pt face enlarged (FaceScale, set
// up in setupFonts()), freeing ~470 KB of flash. An SD family carries real cuts.

#endif  // OMIT_FONTS

// Curated Joyo-kanji + kana + CJK punctuation subset (not the full CJK Unified
// Ideographs block) -- see docs for why: the full block doesn't fit in flash
// alongside everything else. No bold variant; EpdFontFamily::getFont() falls
// back to regular when bold is null, which is fine for an occasional-use
// fallback font.
// Two built-in CJK subsets: 8pt for the UI's small and 10pt rows, 12pt for the 12pt row and
// the reader. No .cpfont ships a UI size, so these are what every device renders UI Japanese
// with -- not just the ones without an SD font.
EpdFont cjk8RegularFont(&notosansjp_joyo_8_regular);
EpdFontFamily cjk8FontFamily(8, &cjk8RegularFont);
EpdFont cjk12RegularFont(&notosansjp_joyo_12_regular);
EpdFontFamily cjk12FontFamily(12, &cjk12RegularFont);
// IPA and stars, for pronunciations and ratings the reader fonts lack.
EpdFont symbols14RegularFont(&symbols_14_regular);
EpdFontFamily symbols14FontFamily(14, &symbols14RegularFont);

#if FREEINK_DEVICE_METALIO_EINK4_PLUS
EpdFont ui10RegularFont(&ubuntu_15_regular_2bit);
EpdFont ui10BoldFont(&ubuntu_15_bold_2bit);
EpdFontFamily ui10FontFamily(15, &ui10RegularFont, &ui10BoldFont);
EpdFont smallRegularFont(&ubuntu_12_regular_2bit);
EpdFontFamily smallFontFamily(12, &smallRegularFont);
EpdFont ui12RegularFont(&ubuntu_18_regular_2bit);
EpdFont ui12BoldFont(&ubuntu_18_bold_2bit);
EpdFontFamily ui12FontFamily(18, &ui12RegularFont, &ui12BoldFont);
#else
EpdFont ui10RegularFont(&ubuntu_10_regular);
EpdFont ui10BoldFont(&ubuntu_10_bold);
EpdFontFamily ui10FontFamily(10, &ui10RegularFont, &ui10BoldFont);
EpdFont smallRegularFont(&ubuntu_8_regular);
EpdFontFamily smallFontFamily(8, &smallRegularFont);

EpdFont ui12RegularFont(&ubuntu_12_regular);
EpdFont ui12BoldFont(&ubuntu_12_bold);
EpdFontFamily ui12FontFamily(12, &ui12RegularFont, &ui12BoldFont);
#endif

void setupFonts(GfxRenderer& renderer) {
  notoserif14FontFamily.setFallback(&cjk12FontFamily);
  renderer.insertFont(NOTOSERIF_14_FONT_ID, notoserif14FontFamily);
#ifndef OMIT_FONTS
  notoserif12FontFamily.setFallback(&cjk12FontFamily);
  renderer.insertFont(NOTOSERIF_12_FONT_ID, notoserif12FontFamily);
  // 16 and 18pt are the 14pt face enlarged; its CJK fallback stays at 12pt, as it was beside
  // the real 16/18pt cuts.
  renderer.insertFont(NOTOSERIF_16_FONT_ID, notoserif14FontFamily);
  renderer.insertFont(NOTOSERIF_18_FONT_ID, notoserif14FontFamily);
  renderer.setFaceScale(NOTOSERIF_16_FONT_ID, 16 * 256 / 14, 256);
  renderer.setFaceScale(NOTOSERIF_18_FONT_ID, 18 * 256 / 14, 256);

#endif  // OMIT_FONTS
#if FREEINK_DEVICE_METALIO_EINK4_PLUS
  for (const auto& [id, pt] :
       {std::pair{ui_serif::FONT_12, 18}, {ui_serif::FONT_14, 21}, {ui_serif::FONT_16, 24}, {ui_serif::FONT_18, 27}}) {
    renderer.insertFont(id, notoserif14FontFamily);
    renderer.setFaceScale(id, pt * 256 / 14, pt * 256 / 12);
  }
#endif
  ui10FontFamily.setFallback(&cjk8FontFamily);
  ui12FontFamily.setFallback(&cjk12FontFamily);
  smallFontFamily.setFallback(&cjk8FontFamily);
#if CROSSPOINT_HIRES_UI_ICONS
  renderer.setHiResIcons(kHiResIcons, sizeof(kHiResIcons) / sizeof(kHiResIcons[0]));
#endif
  renderer.insertFont(UI_10_FONT_ID, ui10FontFamily);
  renderer.insertFont(UI_12_FONT_ID, ui12FontFamily);
  renderer.insertFont(SMALL_FONT_ID, smallFontFamily);
  // Native cuts, but a glyph from an SD font at another size is still drawn at the row's size.
  renderer.setFaceScale(UI_10_FONT_ID, 256, 256, /*sizeFallbacks=*/true);
  renderer.setFaceScale(SMALL_FONT_ID, 256, 256, /*sizeFallbacks=*/true);

  // Set the CJK built-in font as the global last-resort fallback so SD card
  // fonts (and any other font without a per-family fallback) can still render
  // symbols that are in the built-in CJK font but not in the .cpfont file.
  EpdFontFamily::setGlobalFallback(&cjk12FontFamily);
  EpdFontFamily::setBuiltinFallback(&cjk12FontFamily);
  EpdFontFamily::setSymbolFallback(&symbols14FontFamily);

  sdFontSystem.begin(renderer, smallFontFamily, ui10FontFamily, ui12FontFamily);
}
