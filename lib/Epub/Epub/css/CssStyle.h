#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string_view>

// Matches order of PARAGRAPH_ALIGNMENT in CrossPointSettings
enum class CssTextAlign : uint8_t { Justify = 0, Left = 1, Center = 2, Right = 3, None = 4 };
// Number is the UNITLESS form ("line-height: 1.4"), which CSS defines as a multiple of the
// element's own font size. It exists because tryInterpretLength() has no unit to key on and
// falls back to Pixels, which is right for every other property but would turn `line-height:
// 1.4` into 1.4 PIXELS. It resolves exactly like Em in toPixels(); the distinction is kept
// because only line-height produces it and a bare number is not a length.
// Auto is a margin's `auto`: it resolves to 0 like any unknown unit, but the vertical engine reads it as
// block alignment along the column (EBPAJ .block-align-center is `margin: auto 0` in vertical writing).
// For an image's width or height it means no size, see hasImageWidth().
enum class CssUnit : uint8_t { Pixels = 0, Em = 1, Rem = 2, Points = 3, Percent = 4, Number = 5, Auto = 6 };
enum class CssTextDirection : uint8_t { Ltr = 0, Rtl = 1 };

// Represents a CSS length value with its unit, allowing deferred resolution to pixels
struct CssLength {
  float value = 0.0f;
  CssUnit unit = CssUnit::Pixels;

  CssLength() = default;
  CssLength(const float v, const CssUnit u) : value(v), unit(u) {}

  // Returns true if this length can be resolved to pixels with the given context.
  // Percentage units require a non-zero containerWidth to resolve.
  [[nodiscard]] bool isResolvable(const float containerWidth = 0) const {
    return unit != CssUnit::Percent || containerWidth > 0;
  }

  // Resolve to pixels given the current em size (font line height)
  // containerWidth is needed for percentage units (e.g. viewport width)
  [[nodiscard]] float toPixels(const float emSize, const float containerWidth = 0) const {
    switch (unit) {
      case CssUnit::Em:
      case CssUnit::Rem:
      case CssUnit::Number:
        return value * emSize;
      case CssUnit::Points:
        return value * 1.33f;  // Approximate pt to px conversion
      case CssUnit::Percent:
        return value * containerWidth / 100.0f;
      default:
        return value;
    }
  }

  // Resolve to int16_t pixels (for BlockStyle fields)
  [[nodiscard]] int16_t toPixelsInt16(const float emSize, const float containerWidth = 0) const {
    return static_cast<int16_t>(toPixels(emSize, containerWidth));
  }
};

// Font style options matching CSS font-style property
enum class CssFontStyle : uint8_t { Normal = 0, Italic = 1, Inherit = 2 };

// Font weight options - CSS supports 100-900, we simplify to normal/bold
enum class CssFontWeight : uint8_t { Normal = 0, Bold = 1, Inherit = 2 };

// Text decoration options. Values are bit flags so CSS can combine multiple line decorations.
enum class CssTextDecoration : uint8_t { None = 0, Underline = 1, LineThrough = 2 };

constexpr CssTextDecoration operator|(const CssTextDecoration a, const CssTextDecoration b) {
  return static_cast<CssTextDecoration>(static_cast<uint8_t>(a) | static_cast<uint8_t>(b));
}

constexpr CssTextDecoration operator&(const CssTextDecoration a, const CssTextDecoration b) {
  return static_cast<CssTextDecoration>(static_cast<uint8_t>(a) & static_cast<uint8_t>(b));
}

constexpr uint8_t CSS_TEXT_DECORATION_MASK =
    static_cast<uint8_t>(CssTextDecoration::Underline) | static_cast<uint8_t>(CssTextDecoration::LineThrough);

// Display options retained by the block renderer.
enum class CssDisplay : uint8_t { Block = 0, None = 1, InlineBlock = 2, Inline = 3 };
enum class CssBorderLineStyle : uint8_t { Solid = 0, Dotted = 1, Dashed = 2, Double = 3 };

// Vertical alignment options for inline elements (e.g. superscript/subscript)
// Top is `top` and `text-top`: they raise text only when it is smaller than the text around it.
enum class CssVerticalAlign : uint8_t { Baseline = 0, Super = 1, Sub = 2, Top = 3 };

// text-emphasis-style (JP bouten/圏点). Fill x shape collapsed into one enum;
// "none" resets an inherited mark. Parsed from text-emphasis(-style) and the
// -epub-/-webkit- prefixed forms EPUB templates ship.
enum class CssTextEmphasis : uint8_t {
  None = 0,
  FilledDot = 1,
  OpenDot = 2,
  FilledCircle = 3,
  OpenCircle = 4,
  FilledSesame = 5,
  OpenSesame = 6,
  FilledTriangle = 7,
  OpenTriangle = 8,
  FilledDoubleCircle = 9,
  OpenDoubleCircle = 10,
};

// font-variant(-caps): only small-caps is rendering-relevant on e-ink
enum class CssFontVariant : uint8_t { Normal = 0, SmallCaps = 1 };

// list-style-type. CjkDecimal to KatakanaIroha are the Japanese and Chinese counter styles, LowerAlpha to
// LowerGreek the letters (ListMarker tests these ranges). The vertical rule table keeps a type in 5 bits.
enum class CssListStyleType : uint8_t {
  Disc = 0,
  Circle = 1,
  Square = 2,
  Decimal = 3,
  NoMarker = 4,
  CjkDecimal = 5,        // 一〇
  CjkIdeographic = 6,    // 十, 一百零五
  JapaneseInformal = 7,  // 十, 百五
  JapaneseFormal = 8,    // 壱拾, 壱百伍
  Hiragana = 9,          // あ い う
  Katakana = 10,         // ア イ ウ
  HiraganaIroha = 11,    // い ろ は
  KatakanaIroha = 12,    // イ ロ ハ
  LowerAlpha = 13,       // a b c, also lower-latin
  UpperAlpha = 14,       // A B C, also upper-latin
  LowerRoman = 15,       // i ii iii
  UpperRoman = 16,       // I II III
  LowerGreek = 17,       // α β γ, numbers where the font has no Greek letters
};

// Ink polarity for a block, distilled from `color` + `background-color` at PARSE time.
//
// The panel is 1-bit: there is no colour to reproduce, only a contrast POLARITY. So the two
// declarations collapse into this single byte and no RGB ever reaches the rule map or the cache
// -- one real trade book carries 415 rules, and anything stored per rule multiplies by that.
//
// Normal is also the safe fallback in every ambiguous case: it draws the text BLACK regardless of
// what the CSS asked for, so a misjudged rule can never make text invisible. Inverted is only
// chosen when the book explicitly asks for light-on-dark, where dropping the background WOULD
// make the text invisible (the h1 trap: color:#fff on background-color:#a7a9ac).
enum class CssInkMode : uint8_t {
  Normal = 0,    // dark ink straight onto the page
  Inverted = 1,  // light ink on a filled dark panel
  Shaded = 2,    // dark ink on a light gray panel (a light, non-white background-color)
};

// page-break-before / -after / -inside, and the modern break-before / -after / -inside aliases.
//
// Three properties, two bits each, packed into ONE byte on CssStyle (see pageBreaks). A rule map
// holds hundreds of rules in RAM during a parse -- 415 on one real trade book -- so a byte per
// property would cost three times as much for no extra information. `auto` is the zero value, so
// an unstyled rule's byte is 0 and the packing needs no separate "unset" encoding per property.
//
// `page` (and the CSS3 spread keywords) map to Always: this reader has one page per screen, so
// "start a new page on the left/right/recto/verso" can only mean "start a new page".
enum class CssPageBreak : uint8_t { Auto = 0, Always = 1, Avoid = 2 };

// Bit offset of each property inside the packed byte. Bits 6-7 are unused.
enum class CssPageBreakSlot : uint8_t { Before = 0, After = 2, Inside = 4 };

// text-transform. Applied to the TEXT at parse time (ChapterHtmlSlimParser::flushPartWordBuffer),
// so nothing about it reaches the layout or the section cache -- what is cached is the transformed
// word. Capitalize acts on the first letter of a word, which is exactly the unit the parser
// flushes, so it needs no word-boundary scan of its own.
enum class CssTextTransform : uint8_t { None = 0, Uppercase = 1, Lowercase = 2, Capitalize = 3 };

constexpr CssPageBreak cssPageBreakGet(const uint8_t packed, const CssPageBreakSlot slot) {
  return static_cast<CssPageBreak>((packed >> static_cast<uint8_t>(slot)) & 0x03u);
}

constexpr uint8_t cssPageBreakWith(const uint8_t packed, const CssPageBreakSlot slot, const CssPageBreak value) {
  const auto shift = static_cast<uint8_t>(slot);
  return static_cast<uint8_t>((packed & ~(0x03u << shift)) | (static_cast<uint8_t>(value) << shift));
}

// Layout of CssStyle::textFlags. Two properties in ONE byte, exactly like CssStyle::pageBreaks and
// for the same reason: a heavy book holds hundreds of rules in RAM during a parse (415 observed),
// so a byte per property costs twice as much for no extra information.
//   bits 0-1  CssTextTransform
//   bit  2    hyphens: none  (the ONLY hyphens value that changes anything -- see hyphensNone())
//   bit  3    white-space: pre / pre-wrap / break-spaces (spaces and line breaks kept)
//   bit  4    white-space: pre-line (line breaks kept, spaces collapsed)
//   bit  5    float: left / right
// Set in a fontFamilyListKey() whose list falls back to a sans-serif (Gothic) face.
constexpr uint16_t CSS_FONT_SANS_BIT = 1;

// A font family name as a 16-bit key: quotes and outer spaces stripped, ASCII case folded, never 0,
// CSS_FONT_SANS_BIT clear.
// @font-face rules and font-family declarations meet on this key, so neither needs the other's table.
inline uint16_t fontFamilyKeyOf(std::string_view name) {
  while (!name.empty() &&
         (name.front() == ' ' || name.front() == '\t' || name.front() == '"' || name.front() == '\'')) {
    name.remove_prefix(1);
  }
  while (!name.empty() && (name.back() == ' ' || name.back() == '\t' || name.back() == '"' || name.back() == '\'')) {
    name.remove_suffix(1);
  }
  if (name.empty()) return 0;
  uint32_t h = 2166136261u;
  for (const char c : name) {
    h ^= static_cast<uint8_t>(c >= 'A' && c <= 'Z' ? c + 32 : c);
    h *= 16777619u;
  }
  const auto key = static_cast<uint16_t>((h ^ (h >> 16)) & ~uint32_t{CSS_FONT_SANS_BIT});
  return key != 0 ? key : 2;
}

// Whether a family name says its face is sans-serif: "sans-serif" itself, "sans-serif-ja", "MS Gothic", "ＭＳ
// ゴシック".
inline bool fontFamilyNameIsSans(const std::string_view name) {
  constexpr std::string_view MARKS[] = {"sans", "gothic", "ゴシック"};
  return std::any_of(std::begin(MARKS), std::end(MARKS), [name](const std::string_view mark) {
    return std::search(name.begin(), name.end(), mark.begin(), mark.end(), [](const char a, const char b) {
             return (a >= 'A' && a <= 'Z' ? a + 32 : a) == b;
           }) != name.end();
  });
}

// The key of the first family in a font-family list that is not a generic or CSS-wide keyword, with
// CSS_FONT_SANS_BIT when the first name in the list that tells is a sans-serif one, not "serif".
// 0 when there is neither, which means "the reader font".
inline uint16_t fontFamilyListKey(std::string_view list) {
  constexpr std::string_view GENERIC[] = {"serif",   "sans-serif", "monospace", "cursive",  "fantasy",      "system-ui",
                                          "inherit", "initial",    "unset",     "ui-serif", "ui-sans-serif"};
  uint16_t family = 0;
  bool sans = false;
  bool typeKnown = false;
  while (!list.empty()) {
    const size_t comma = list.find(',');
    const std::string_view item = list.substr(0, comma);
    std::string_view bare = item;
    while (!bare.empty() && (bare.front() == ' ' || bare.front() == '\t')) bare.remove_prefix(1);
    while (!bare.empty() && (bare.back() == ' ' || bare.back() == '\t')) bare.remove_suffix(1);
    const auto is = [bare](const std::string_view g) {
      return bare.size() == g.size() && std::equal(bare.begin(), bare.end(), g.begin(), [](char a, char b) {
               return (a >= 'A' && a <= 'Z' ? a + 32 : a) == b;
             });
    };
    if (family == 0 && std::none_of(std::begin(GENERIC), std::end(GENERIC), is)) family = fontFamilyKeyOf(bare);
    if (!typeKnown) {
      sans = fontFamilyNameIsSans(bare);
      typeKnown = sans || is("serif") || is("ui-serif");
    }
    if (comma == std::string_view::npos) break;
    list.remove_prefix(comma + 1);
  }
  return sans ? static_cast<uint16_t>(family | CSS_FONT_SANS_BIT) : family;
}

constexpr uint8_t CSS_TEXT_TRANSFORM_MASK = 0x03;
constexpr uint8_t CSS_HYPHENS_NONE_BIT = 1 << 2;
constexpr uint8_t CSS_PRESERVE_WHITESPACE_BIT = 1 << 3;
constexpr uint8_t CSS_PRE_LINE_BIT = 1 << 4;
constexpr uint8_t CSS_FLOATED_BIT = 1 << 5;
constexpr uint8_t CSS_WHITE_SPACE_MASK = CSS_PRESERVE_WHITESPACE_BIT | CSS_PRE_LINE_BIT;

// white-space, as far as layout tells the values apart: nowrap reads as Normal, pre-wrap and break-spaces as Pre.
enum class CssWhiteSpace : uint8_t { Normal, Pre, PreLine };

// Bitmask for tracking which properties have been explicitly set
struct CssPropertyFlags {
  uint16_t textAlign : 1;
  uint16_t fontStyle : 1;
  uint16_t fontWeight : 1;
  uint16_t textDecoration : 1;
  uint16_t textIndent : 1;
  uint16_t marginTop : 1;
  uint16_t marginBottom : 1;
  uint16_t marginLeft : 1;
  uint16_t marginRight : 1;
  uint16_t paddingTop : 1;
  uint16_t paddingBottom : 1;
  uint16_t paddingLeft : 1;
  uint16_t paddingRight : 1;
  uint16_t imageHeight : 1;
  uint16_t imageWidth : 1;
  uint16_t display : 1;
  uint16_t direction : 1;
  uint16_t verticalAlign : 1;
  uint16_t border : 1;
  uint16_t textEmphasis : 1;
  uint16_t fontVariant : 1;
  uint16_t listStyleType : 1;
  uint16_t fontSize : 1;
  uint16_t inkMode : 1;
  uint16_t pageBreak : 1;
  uint16_t lineHeight : 1;
  uint16_t textTransform : 1;
  uint16_t hyphens : 1;
  uint16_t letterSpacing : 1;
  uint16_t whiteSpace : 1;
  uint16_t fontFamily : 1;
  uint16_t cssFloat : 1;

  CssPropertyFlags()
      : textAlign(0),
        fontStyle(0),
        fontWeight(0),
        textDecoration(0),
        textIndent(0),
        marginTop(0),
        marginBottom(0),
        marginLeft(0),
        marginRight(0),
        paddingTop(0),
        paddingBottom(0),
        paddingLeft(0),
        paddingRight(0),
        imageHeight(0),
        imageWidth(0),
        display(0),
        direction(0),
        verticalAlign(0),
        border(0),
        textEmphasis(0),
        fontVariant(0),
        listStyleType(0),
        fontSize(0),
        inkMode(0),
        pageBreak(0),
        lineHeight(0),
        textTransform(0),
        hyphens(0),
        letterSpacing(0),
        whiteSpace(0),
        fontFamily(0),
        cssFloat(0) {}

  // EVERY flag above must appear in both anySet() and clearAll(). An omission is silent and
  // total: anySet() gates processRuleBlockWithStyle's first line, so a rule that defines only
  // the missing property is discarded before it is ever stored or cached. `border` was left out
  // of both, which is why no EBPAJ `.k-*` boxed block ever drew a border.
  [[nodiscard]] bool anySet() const {
    return textAlign || fontStyle || fontWeight || textDecoration || textIndent || marginTop || marginBottom ||
           marginLeft || marginRight || paddingTop || paddingBottom || paddingLeft || paddingRight || imageHeight ||
           imageWidth || display || direction || verticalAlign || border || textEmphasis || fontVariant ||
           listStyleType || fontSize || inkMode || pageBreak || lineHeight || textTransform || hyphens ||
           letterSpacing || whiteSpace || fontFamily || cssFloat;
  }

  void clearAll() {
    textAlign = fontStyle = fontWeight = textDecoration = textIndent = 0;
    marginTop = marginBottom = marginLeft = marginRight = 0;
    paddingTop = paddingBottom = paddingLeft = paddingRight = 0;
    imageHeight = imageWidth = display = direction = verticalAlign = border = 0;
    textEmphasis = fontVariant = listStyleType = fontSize = inkMode = pageBreak = lineHeight = 0;
    textTransform = hyphens = letterSpacing = whiteSpace = fontFamily = cssFloat = 0;
  }
};

// Cache serializes defined flags as uint32_t with bit indices 0..31: the word is full.
static_assert(sizeof(CssPropertyFlags) <= sizeof(uint32_t),
              "CssPropertyFlags exceeds 32 bits; update cache read/write in CssParser.cpp");
static_assert(sizeof(CssPropertyFlags) * 8 >= 19,
              "CssPropertyFlags has fewer bits than properties; update bitfield widths");

// Represents a collection of CSS style properties
// Only stores properties relevant to e-ink text rendering
// Length values are stored as CssLength (value + unit) for deferred resolution
struct CssStyle {
  CssTextAlign textAlign = CssTextAlign::Left;
  CssFontStyle fontStyle = CssFontStyle::Normal;
  CssFontWeight fontWeight = CssFontWeight::Normal;
  CssTextDecoration textDecoration = CssTextDecoration::None;
  CssTextDirection direction = CssTextDirection::Ltr;

  CssLength textIndent;     // First-line indent (deferred resolution)
  CssLength marginTop;      // Vertical spacing before block
  CssLength marginBottom;   // Vertical spacing after block
  CssLength marginLeft;     // Horizontal spacing left of block
  CssLength marginRight;    // Horizontal spacing right of block
  CssLength paddingTop;     // Padding before
  CssLength paddingBottom;  // Padding after
  CssLength paddingLeft;    // Padding left
  CssLength paddingRight;   // Padding right
  CssLength imageHeight;    // Height for img (e.g. 2em) – width derived from aspect ratio when only height set
  CssLength imageWidth;     // Width for img when both or only width set
  // font-size, kept as a raw length: the em base is the READER's font size (not a fixed 16px),
  // and the usable sizes depend on the loaded family, so resolution happens at layout time in
  // cssBlockFontId() (Epub/ReaderFontScale.h). Keyword values are stored as em multiples.
  CssLength fontSize;
  // line-height, kept as a raw length for the same reason font-size is: its em base is the
  // BLOCK's own font size, which is only known once font-size has been resolved to a font id.
  // A unitless number carries CssUnit::Number. Turned into a percentage of the reader's
  // computed leading at layout time by cssLineHeightPercent() (Epub/ReaderFontScale.h), where
  // the user's Line Spacing setting clamps it.
  CssLength lineHeight;
  // letter-spacing (tracking), kept as a raw length like the two above: `0.05em` has to resolve
  // against the BLOCK's own font size, which only exists once font-size has become a font id.
  // Turned into a whole-pixel per-glyph delta at layout time by cssLetterSpacingPx()
  // (Epub/ReaderFontScale.h). `normal` leaves the property unset, which is the same as 0.
  CssLength letterSpacing;
  CssDisplay display = CssDisplay::Block;                       // display property
  CssVerticalAlign verticalAlign = CssVerticalAlign::Baseline;  // vertical-align (super/sub positioning)
  // Packed border byte: low nibble is TOP/RIGHT/BOTTOM/LEFT, bits 4..5 are the line style,
  // bits 6..7 encode widths 1..4 px. Packing preserves the v18 per-rule RAM footprint while
  // retaining enough of the publisher's border declaration for 1-bit rendering.
  static constexpr uint8_t BORDER_TOP = 1 << 0;
  static constexpr uint8_t BORDER_RIGHT = 1 << 1;
  static constexpr uint8_t BORDER_BOTTOM = 1 << 2;
  static constexpr uint8_t BORDER_LEFT = 1 << 3;
  static constexpr uint8_t BORDER_ALL = 0x0F;
  static constexpr uint8_t BORDER_EDGE_MASK = 0x0F;
  static constexpr uint8_t BORDER_STYLE_SHIFT = 4;
  static constexpr uint8_t BORDER_STYLE_MASK = 0x30;
  static constexpr uint8_t BORDER_WIDTH_SHIFT = 6;
  static constexpr uint8_t BORDER_WIDTH_MASK = 0xC0;
  // Summary of the border: which edges, and the style and width last declared. The vertical engine
  // and tables read it; borderSides below holds each side's own. A border property sets both.
  uint8_t borderEdges = 0;
  [[nodiscard]] static constexpr uint8_t makeBorderSpec(const uint8_t edges, const CssBorderLineStyle style,
                                                        const uint8_t width) {
    const uint8_t clampedWidth = width < 1 ? 1 : (width > 4 ? 4 : width);
    return static_cast<uint8_t>((edges & BORDER_EDGE_MASK) | (static_cast<uint8_t>(style) << BORDER_STYLE_SHIFT) |
                                ((clampedWidth - 1) << BORDER_WIDTH_SHIFT));
  }
  [[nodiscard]] static constexpr uint8_t edgeMaskOf(const uint8_t spec) { return spec & BORDER_EDGE_MASK; }
  [[nodiscard]] static constexpr CssBorderLineStyle lineStyleOf(const uint8_t spec) {
    return static_cast<CssBorderLineStyle>((spec & BORDER_STYLE_MASK) >> BORDER_STYLE_SHIFT);
  }
  [[nodiscard]] static constexpr uint8_t lineWidthOf(const uint8_t spec) {
    return static_cast<uint8_t>(((spec & BORDER_WIDTH_MASK) >> BORDER_WIDTH_SHIFT) + 1);
  }
  [[nodiscard]] uint8_t borderEdgeMask() const { return edgeMaskOf(borderEdges); }
  [[nodiscard]] CssBorderLineStyle borderLineStyle() const { return lineStyleOf(borderEdges); }
  [[nodiscard]] uint8_t borderLineWidth() const { return lineWidthOf(borderEdges); }
  void setBorderSpec(const uint8_t edges, const CssBorderLineStyle style, const uint8_t width) {
    borderEdges = makeBorderSpec(edges, style, width);
  }
  void setBorderEdgeMask(const uint8_t edges) {
    borderEdges = static_cast<uint8_t>((borderEdges & ~BORDER_EDGE_MASK) | (edges & BORDER_EDGE_MASK));
  }

  // Each side's own style and width, as a spec whose edge mask is that side's bit alone (0 = no
  // line). borderEdges stays the summary the vertical engine and edge-mask callers read.
  static constexpr uint8_t BORDER_SIDE_BITS[4] = {BORDER_TOP, BORDER_RIGHT, BORDER_BOTTOM, BORDER_LEFT};
  uint8_t borderSides[4] = {};  // top, right, bottom, left
  void setBorderSide(const size_t side, const bool drawn, const CssBorderLineStyle style, const uint8_t width) {
    borderSides[side] = drawn ? makeBorderSpec(BORDER_SIDE_BITS[side], style, width) : 0;
  }
  void setBorderSides(const uint8_t edges, const CssBorderLineStyle style, const uint8_t width) {
    for (size_t side = 0; side < 4; ++side) setBorderSide(side, edges & BORDER_SIDE_BITS[side], style, width);
  }

  CssTextEmphasis textEmphasis = CssTextEmphasis::None;     // JP bouten marks
  CssFontVariant fontVariant = CssFontVariant::Normal;      // small-caps
  CssListStyleType listStyleType = CssListStyleType::Disc;  // list markers
  // color + background-color, distilled to a polarity. See CssInkMode; derived in
  // CssParser::resolveInkMode() from the two colours' luma, which are never stored.
  CssInkMode inkMode = CssInkMode::Normal;
  // page-break-{before,after,inside} packed two bits per property. See CssPageBreak.
  uint8_t pageBreaks = 0;

  [[nodiscard]] CssPageBreak pageBreakBefore() const { return cssPageBreakGet(pageBreaks, CssPageBreakSlot::Before); }
  [[nodiscard]] CssPageBreak pageBreakAfter() const { return cssPageBreakGet(pageBreaks, CssPageBreakSlot::After); }
  [[nodiscard]] CssPageBreak pageBreakInside() const { return cssPageBreakGet(pageBreaks, CssPageBreakSlot::Inside); }
  void setPageBreak(const CssPageBreakSlot slot, const CssPageBreak value) {
    pageBreaks = cssPageBreakWith(pageBreaks, slot, value);
  }

  // text-transform + hyphens, packed. See CSS_TEXT_TRANSFORM_MASK.
  uint8_t textFlags = 0;
  // `content` of a ::before or ::after rule: the width of its white space in eighths of an em, plus CONTENT_EMPTY.
  static constexpr uint8_t CONTENT_UNSET = 0;
  static constexpr uint8_t CONTENT_EMPTY = 1;    // content: ""
  static constexpr uint8_t CONTENT_OTHER = 255;  // text, a picture or none: adds no space
  uint8_t content = CONTENT_UNSET;
  [[nodiscard]] bool isContentSpace() const { return content != CONTENT_UNSET && content != CONTENT_OTHER; }
  [[nodiscard]] float contentSpaceEm() const {
    return isContentSpace() ? static_cast<float>(content - CONTENT_EMPTY) / 8.0f : 0.0f;
  }

  [[nodiscard]] CssTextTransform textTransform() const {
    return static_cast<CssTextTransform>(textFlags & CSS_TEXT_TRANSFORM_MASK);
  }
  void setTextTransform(const CssTextTransform value) {
    textFlags = static_cast<uint8_t>((textFlags & ~CSS_TEXT_TRANSFORM_MASK) | static_cast<uint8_t>(value));
  }
  // Only `hyphens: none` is recorded. `auto`/`manual` are the states the reader is already in
  // (the user's global Hyphenation setting decides), so storing them would be recording a
  // request the book cannot make: a book may SUPPRESS hyphenation, never force it on.
  [[nodiscard]] bool hyphensNone() const { return (textFlags & CSS_HYPHENS_NONE_BIT) != 0; }
  void setHyphensNone(const bool value) {
    textFlags = static_cast<uint8_t>(value ? (textFlags | CSS_HYPHENS_NONE_BIT)
                                           : (textFlags & static_cast<uint8_t>(~CSS_HYPHENS_NONE_BIT)));
  }
  [[nodiscard]] bool floated() const { return (textFlags & CSS_FLOATED_BIT) != 0; }
  void setFloated(const bool value) {
    textFlags = static_cast<uint8_t>(value ? (textFlags | CSS_FLOATED_BIT)
                                           : (textFlags & static_cast<uint8_t>(~CSS_FLOATED_BIT)));
  }
  [[nodiscard]] CssWhiteSpace whiteSpace() const {
    if ((textFlags & CSS_PRESERVE_WHITESPACE_BIT) != 0) return CssWhiteSpace::Pre;
    return (textFlags & CSS_PRE_LINE_BIT) != 0 ? CssWhiteSpace::PreLine : CssWhiteSpace::Normal;
  }
  void setWhiteSpace(const CssWhiteSpace value) {
    const uint8_t bit = value == CssWhiteSpace::Pre       ? CSS_PRESERVE_WHITESPACE_BIT
                        : value == CssWhiteSpace::PreLine ? CSS_PRE_LINE_BIT
                                                          : 0;
    textFlags = static_cast<uint8_t>((textFlags & static_cast<uint8_t>(~CSS_WHITE_SPACE_MASK)) | bit);
  }

  // font-family as fontFamilyListKey(); 0 = the reader font.
  uint16_t fontFamilyKey = 0;

  CssPropertyFlags defined;  // Tracks which properties were explicitly set

  // This style with every property but font-family unset.
  [[nodiscard]] CssStyle fontFamilyOnly() const {
    CssStyle only;
    only.fontFamilyKey = fontFamilyKey;
    only.defined.fontFamily = defined.fontFamily;
    return only;
  }

  // Apply properties from another style, only overwriting if the other style
  // has that property explicitly defined
  void applyOver(const CssStyle& base) {
    if (base.hasTextAlign()) {
      textAlign = base.textAlign;
      defined.textAlign = 1;
    }
    if (base.hasFontStyle()) {
      fontStyle = base.fontStyle;
      defined.fontStyle = 1;
    }
    if (base.hasFontWeight()) {
      fontWeight = base.fontWeight;
      defined.fontWeight = 1;
    }
    if (base.hasTextDecoration()) {
      textDecoration = base.textDecoration;
      defined.textDecoration = 1;
    }
    if (base.hasTextIndent()) {
      textIndent = base.textIndent;
      defined.textIndent = 1;
    }
    if (base.hasMarginTop()) {
      marginTop = base.marginTop;
      defined.marginTop = 1;
    }
    if (base.hasMarginBottom()) {
      marginBottom = base.marginBottom;
      defined.marginBottom = 1;
    }
    if (base.hasMarginLeft()) {
      marginLeft = base.marginLeft;
      defined.marginLeft = 1;
    }
    if (base.hasMarginRight()) {
      marginRight = base.marginRight;
      defined.marginRight = 1;
    }
    if (base.hasPaddingTop()) {
      paddingTop = base.paddingTop;
      defined.paddingTop = 1;
    }
    if (base.hasPaddingBottom()) {
      paddingBottom = base.paddingBottom;
      defined.paddingBottom = 1;
    }
    if (base.hasPaddingLeft()) {
      paddingLeft = base.paddingLeft;
      defined.paddingLeft = 1;
    }
    if (base.hasPaddingRight()) {
      paddingRight = base.paddingRight;
      defined.paddingRight = 1;
    }
    if (base.defined.imageHeight) {  // also `auto`
      imageHeight = base.imageHeight;
      defined.imageHeight = 1;
    }
    if (base.defined.imageWidth) {
      imageWidth = base.imageWidth;
      defined.imageWidth = 1;
    }
    if (base.hasDisplay()) {
      display = base.display;
      defined.display = 1;
    }
    if (base.hasDirection()) {
      direction = base.direction;
      defined.direction = 1;
    }
    if (base.hasVerticalAlign()) {
      verticalAlign = base.verticalAlign;
      defined.verticalAlign = 1;
    }
    if (base.hasBorder()) {
      borderEdges = base.borderEdges;
      memcpy(borderSides, base.borderSides, sizeof(borderSides));
      defined.border = 1;
    }
    if (base.hasTextEmphasis()) {
      textEmphasis = base.textEmphasis;
      defined.textEmphasis = 1;
    }
    if (base.hasFontVariant()) {
      fontVariant = base.fontVariant;
      defined.fontVariant = 1;
    }
    if (base.hasListStyleType()) {
      listStyleType = base.listStyleType;
      defined.listStyleType = 1;
    }
    if (base.hasFontSize()) {
      fontSize = base.fontSize;
      defined.fontSize = 1;
    }
    if (base.hasLineHeight()) {
      lineHeight = base.lineHeight;
      defined.lineHeight = 1;
    }
    if (base.hasLetterSpacing()) {
      letterSpacing = base.letterSpacing;
      defined.letterSpacing = 1;
    }
    // Per property, not a whole-byte copy, for the same reason pageBreaks merges per slot: two
    // stylesheets can style one selector, one with text-transform and one with hyphens, and a
    // byte copy would let the later record silently drop the earlier property.
    if (base.hasTextTransform()) {
      setTextTransform(base.textTransform());
      defined.textTransform = 1;
    }
    if (base.hasHyphens()) {
      setHyphensNone(base.hyphensNone());
      defined.hyphens = 1;
    }
    if (base.hasWhiteSpace()) {
      setWhiteSpace(base.whiteSpace());
      defined.whiteSpace = 1;
    }
    if (base.defined.cssFloat) {
      setFloated(base.floated());
      defined.cssFloat = 1;
    }
    if (base.hasFontFamily()) {
      fontFamilyKey = base.fontFamilyKey;
      defined.fontFamily = 1;
    }
    if (base.content != CONTENT_UNSET) content = base.content;
    if (base.hasInkMode()) {
      inkMode = base.inkMode;
      defined.inkMode = 1;
    }
    if (base.hasPageBreak()) {
      // Per property, not a whole-byte copy: two files can style the same selector, one with
      // `page-break-after: avoid` and one with `page-break-inside: avoid`, and a byte copy would
      // let the later record silently drop the earlier property. Auto never overwrites, which is
      // also what makes it safe to merge without a defined bit per property.
      if (base.pageBreakBefore() != CssPageBreak::Auto) setPageBreak(CssPageBreakSlot::Before, base.pageBreakBefore());
      if (base.pageBreakAfter() != CssPageBreak::Auto) setPageBreak(CssPageBreakSlot::After, base.pageBreakAfter());
      if (base.pageBreakInside() != CssPageBreak::Auto) setPageBreak(CssPageBreakSlot::Inside, base.pageBreakInside());
      defined.pageBreak = 1;
    }
  }

  [[nodiscard]] bool hasTextAlign() const { return defined.textAlign; }
  [[nodiscard]] bool hasFontStyle() const { return defined.fontStyle; }
  [[nodiscard]] bool hasFontWeight() const { return defined.fontWeight; }
  [[nodiscard]] bool hasTextDecoration() const { return defined.textDecoration; }
  [[nodiscard]] bool hasTextIndent() const { return defined.textIndent; }
  [[nodiscard]] bool hasMarginTop() const { return defined.marginTop; }
  [[nodiscard]] bool hasMarginBottom() const { return defined.marginBottom; }
  [[nodiscard]] bool hasMarginLeft() const { return defined.marginLeft; }
  [[nodiscard]] bool hasMarginRight() const { return defined.marginRight; }
  [[nodiscard]] bool hasPaddingTop() const { return defined.paddingTop; }
  [[nodiscard]] bool hasPaddingBottom() const { return defined.paddingBottom; }
  [[nodiscard]] bool hasPaddingLeft() const { return defined.paddingLeft; }
  [[nodiscard]] bool hasPaddingRight() const { return defined.paddingRight; }
  [[nodiscard]] bool hasImageHeight() const { return defined.imageHeight && imageHeight.unit != CssUnit::Auto; }
  [[nodiscard]] bool hasImageWidth() const { return defined.imageWidth && imageWidth.unit != CssUnit::Auto; }
  [[nodiscard]] bool hasDisplay() const { return defined.display; }
  // A width that holds whatever the text is: only a floated or inline-block element has one, and a percentage is a part
  // of the page, not a space between words.
  [[nodiscard]] bool hasFixedWidth() const {
    return hasImageWidth() && imageWidth.unit != CssUnit::Percent &&
           (floated() || (hasDisplay() && display == CssDisplay::InlineBlock));
  }
  // display: block puts the element on lines of its own. Not a floated one: text runs beside it.
  [[nodiscard]] bool isDisplayBlock() const { return defined.display && display == CssDisplay::Block && !floated(); }
  [[nodiscard]] bool hasDirection() const { return defined.direction; }
  [[nodiscard]] bool hasVerticalAlign() const { return defined.verticalAlign; }
  [[nodiscard]] bool hasBorder() const { return defined.border; }
  [[nodiscard]] bool hasTextEmphasis() const { return defined.textEmphasis; }
  [[nodiscard]] bool hasFontVariant() const { return defined.fontVariant; }
  [[nodiscard]] bool hasListStyleType() const { return defined.listStyleType; }
  [[nodiscard]] bool hasFontSize() const { return defined.fontSize; }
  // `line-height: normal` (and inherit/initial) leaves this clear, so the block keeps the
  // reader's own leading rather than an assertion the book never made.
  [[nodiscard]] bool hasLineHeight() const { return defined.lineHeight; }
  // Distinguishes "the book said nothing about colour" from "the book set colours and they came
  // out Normal" -- an explicit Normal must be able to cancel an inherited Inverted panel.
  [[nodiscard]] bool hasInkMode() const { return defined.inkMode; }
  // Set when ANY of the three page-break properties resolved to something other than auto; the
  // packed byte then says which. An all-auto declaration leaves the flag clear so it cannot make
  // an otherwise empty rule look worth keeping.
  [[nodiscard]] bool hasPageBreak() const { return defined.pageBreak; }
  // Set only when the declaration named a transform this engine can apply -- `none` included,
  // because an explicit `none` must be able to cancel an ancestor's `uppercase`.
  [[nodiscard]] bool hasTextTransform() const { return defined.textTransform; }
  // Set by any recognised `hyphens` value, so `hyphens: auto` on a child cancels an ancestor's
  // `hyphens: none` instead of inheriting it. The stored bit still says only "suppress or not".
  [[nodiscard]] bool hasHyphens() const { return defined.hyphens; }
  // `letter-spacing: normal` leaves this clear; 0 and unset render identically, but the flag
  // still lets an explicit `normal` stop the cascade from inheriting a parent's tracking.
  [[nodiscard]] bool hasLetterSpacing() const { return defined.letterSpacing; }
  [[nodiscard]] bool hasWhiteSpace() const { return defined.whiteSpace; }
  [[nodiscard]] bool hasFontFamily() const { return defined.fontFamily; }

  void reset() {
    textAlign = CssTextAlign::Left;
    fontStyle = CssFontStyle::Normal;
    fontWeight = CssFontWeight::Normal;
    textDecoration = CssTextDecoration::None;
    direction = CssTextDirection::Ltr;
    textIndent = CssLength{};
    marginTop = marginBottom = marginLeft = marginRight = CssLength{};
    paddingTop = paddingBottom = paddingLeft = paddingRight = CssLength{};
    imageHeight = imageWidth = CssLength{};
    fontSize = CssLength{};
    lineHeight = CssLength{};
    letterSpacing = CssLength{};
    display = CssDisplay::Block;
    verticalAlign = CssVerticalAlign::Baseline;
    borderEdges = 0;
    memset(borderSides, 0, sizeof(borderSides));
    textEmphasis = CssTextEmphasis::None;
    fontVariant = CssFontVariant::Normal;
    listStyleType = CssListStyleType::Disc;
    inkMode = CssInkMode::Normal;
    pageBreaks = 0;
    textFlags = 0;
    content = CONTENT_UNSET;
    defined.clearAll();
  }
};
