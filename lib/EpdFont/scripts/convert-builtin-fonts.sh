#!/bin/bash

set -e

cd "$(dirname "$0")"

READER_FONT_STYLES=("Regular" "Italic" "Bold" "BoldItalic")
# 16 and 18pt draw the 14pt face enlarged (FaceScale in src/FontSetup.cpp); no cuts are generated.
NOTOSERIF_FONT_SIZES=(12 14)

for size in ${NOTOSERIF_FONT_SIZES[@]}; do
  for style in ${READER_FONT_STYLES[@]}; do
    font_name="notoserif_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')"
    font_path="../builtinFonts/source/NotoSerif/NotoSerif-${style}.ttf"
    output_path="../builtinFonts/${font_name}.h"
    python fontconvert.py $font_name $size $font_path --2bit --compress --pnum --zopfli > $output_path
    echo "Generated $output_path"
  done
done

UI_FONT_SIZES=(10 12)
UI_FONT_STYLES=("Regular" "Bold")

# Arabic glyphs for UI text (menus, file browser titles). The built-in fonts
# must cover the *output* of MiniBidi's do_shape() — contextual presentation
# forms — not base letters, or shaped UI text silently drops glyphs.
# Curated for firmware-size budget: core Arabic (Presentation Forms-B,
# incl. the Lam-Alef ligature forms) plus the Farsi/Urdu extra letters'
# Presentation Forms-A blocks, the few characters shaping leaves at their
# base codepoint, Arabic punctuation, and both digit sets. No harakat and
# no Sindhi/Pashto/Kurdish forms — book text gets those from SD-card fonts.
ARABIC_INTERVALS=(
  --additional-intervals 0x060C,0x060C  # Arabic comma
  --additional-intervals 0x061B,0x061B  # Arabic semicolon
  --additional-intervals 0x061F,0x061F  # Arabic question mark
  --additional-intervals 0x0621,0x0621  # hamza (non-joining, never shaped)
  --additional-intervals 0x0640,0x0640  # tatweel
  --additional-intervals 0x0654,0x0654  # Persian/Urdu ezafe hamza, Arabic hamza carriers
  --additional-intervals 0x0660,0x0669  # Arabic-Indic digits
  --additional-intervals 0x06BA,0x06BA  # noon ghunna base (initial/medial keep base cp)
  --additional-intervals 0x06D4,0x06D4  # Urdu full stop
  --additional-intervals 0x06D5,0x06D5  # ae (isolated; Kurdish/Uyghur/Ottoman) — has no presentation form
  --additional-intervals 0x06F0,0x06F9  # extended Arabic-Indic digits (Farsi/Urdu)
  --additional-intervals 0xFB56,0xFB59  # peh (Farsi)
  --additional-intervals 0xFB66,0xFB69  # tteh (Urdu)
  --additional-intervals 0xFB7A,0xFB7D  # tcheh (Farsi)
  --additional-intervals 0xFB88,0xFB95  # ddal, jeh, rreh (Urdu), keheh, gaf (Farsi/Urdu)
  --additional-intervals 0xFB9E,0xFB9F  # noon ghunna isolated/final (Urdu)
  --additional-intervals 0xFBA6,0xFBB1  # heh goal, heh doachashmee, yeh barree(+hamza) (Urdu)
  --additional-intervals 0xFBFC,0xFBFF  # farsi yeh (Farsi/Urdu)
  --additional-intervals 0xFE80,0xFEFC  # Presentation Forms-B: core Arabic + Lam-Alef
)

for size in ${UI_FONT_SIZES[@]}; do
  for style in ${UI_FONT_STYLES[@]}; do
    font_name="ubuntu_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')"
    font_path="../builtinFonts/source/Ubuntu/Ubuntu-${style}.ttf"
    latin_fallback_path="../builtinFonts/source/NotoSans/NotoSans-${style}.ttf"
    hebrew_path="../builtinFonts/source/NotoSansHebrew/NotoSansHebrew-${style}.ttf"
    arabic_path="../builtinFonts/source/NotoSansArabic/NotoSansArabic-${style}.ttf"
    # Ubuntu lacks the Latin Extended Additional block (U+1EA0-U+1EF9) used for
    # Vietnamese tone marks. Append a Vietnamese-only Ubuntu cut so those glyphs
    # are filled from it while every glyph Ubuntu already has stays unchanged
    # (fontstack is ordered by descending priority).
    viet_path="../builtinFonts/source/Ubuntu/Ubuntu-Vietnamese-${style}.ttf"
    output_path="../builtinFonts/${font_name}.h"
    python fontconvert.py $font_name $size $font_path $latin_fallback_path $hebrew_path $arabic_path $viet_path \
      --compress --zopfli --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" > $output_path
    echo "Generated $output_path"
  done
done

# The small UI face is Ubuntu too, so UI text stays in one family at every size. Its stems stay at
# an even 2 px (a lower threshold rounds only the digits up to 3, which reads as bold); widening
# the outlines by 5/16 px fills out curves and horizontal strokes, so the text reads clearly
# without looking heavier.
python fontconvert.py ubuntu_8_regular 8 \
  ../builtinFonts/source/Ubuntu/Ubuntu-Regular.ttf \
  ../builtinFonts/source/NotoSans/NotoSans-Regular.ttf \
  ../builtinFonts/source/NotoSansHebrew/NotoSansHebrew-Regular.ttf \
  ../builtinFonts/source/NotoSansArabic/NotoSansArabic-Regular.ttf \
  ../builtinFonts/source/Ubuntu/Ubuntu-Vietnamese-Regular.ttf \
  --compress --zopfli --bw-threshold 6 --embolden-x 20 --embolden-y 20 --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" \
  > ../builtinFonts/ubuntu_8_regular.h

# Last-resort symbols for every font (EpdFontFamily::setSymbolFallback): IPA letters and modifiers
# from Noto Serif, the bullet operator from Ubuntu, and the stars from Noto Sans CJK JP, which is not
# in the repository. Set STAR_FONT to its NotoSansCJKjp-Regular.otf to regenerate this header; it is
# skipped otherwise.
if [ -n "${STAR_FONT:-}" ]; then
  python fontconvert.py symbols_14_regular 14 ../builtinFonts/source/NotoSerif/NotoSerif-Regular.ttf "$STAR_FONT" \
    ../builtinFonts/source/Ubuntu/Ubuntu-Regular.ttf \
    --2bit --compress --zopfli --only-additional-intervals \
    --additional-intervals 0x0250,0x02FF --additional-intervals 0x2219,0x2219 --additional-intervals 0x2605,0x2606 > ../builtinFonts/symbols_14_regular.h
  echo "Generated ../builtinFonts/symbols_14_regular.h"
else
  echo "Skipped ../builtinFonts/symbols_14_regular.h: STAR_FONT is not set"
fi

# Native 2-bit faces for the Plus at 1.5x. UI glyphs are drawn without prewarming.
for spec in "12 Regular" "15 Regular" "15 Bold" "18 Regular" "18 Bold"; do
  read -r size style <<< "$spec"
  font_name="ubuntu_${size}_$(echo $style | tr '[:upper:]' '[:lower:]')_2bit"
  # Same weights as the 1-bit UI faces above.
  ui_style=$([ "$style" = "Bold" ] && echo ExtraBold || echo SemiBold)
  python fontconvert.py $font_name $size \
    ../builtinFonts/source/Ubuntu/UbuntuSans-${ui_style}.ttf \
    ../builtinFonts/source/NotoSans/NotoSans-${ui_style}.ttf \
    ../builtinFonts/source/NotoSansHebrew/NotoSansHebrew-${ui_style}.ttf \
    ../builtinFonts/source/NotoSansArabic/NotoSansArabic-${ui_style}.ttf \
    ../builtinFonts/source/Ubuntu/Ubuntu-Vietnamese-${style}.ttf \
    --2bit --additional-intervals 0x05D0,0x05EA "${ARABIC_INTERVALS[@]}" --force-autohint > ../builtinFonts/${font_name}.h
  echo "Generated ../builtinFonts/${font_name}.h"
done

echo ""
python dedupe_font_tables.py ../builtinFonts/

echo "Running compression verification..."
python verify_compression.py ../builtinFonts/
