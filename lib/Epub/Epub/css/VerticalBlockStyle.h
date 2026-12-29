#pragma once

#include <cstdint>
#include <optional>

#include "CssStyle.h"

// What vertical text takes from an element's style, with lengths in em: the layout turns them into cells.
struct VerticalBlockStyle {
  // Where auto margins along the column put the whole block.
  enum class BlockAlign : uint8_t { None, Center, End };

  float startEm = 0;   // margin-top: every column of the block starts this many cells down
  float beforeEm = 0;  // margin-right: extra gap before the block's first column
  float afterEm = 0;   // margin-left: extra gap after the block's last column
  // text-indent: a paragraph's first column starts this far down. Negative for a hanging indent (negative text-indent
  // with a padding-top): the other columns start this far down instead.
  std::optional<float> indentEm;
  float fontScale = 0;             // font-size as a multiple of the body's or the parent's size; 0 = not set
  bool fontScaleOfParent = false;  // em and %, not px, rem and keywords
  bool alignSet = false;           // text-align, at the head of the column unless one of these is set:
  bool alignCenter = false;
  bool alignEnd = false;     // text-align: right -> each column ends at the foot
  bool hidden = false;       // display: none
  bool ownLines = false;     // display: block, see CssStyle::isDisplayBlock()
  bool superscript = false;  // not drawn raised; it tells a footnote number from other links
  BlockAlign blockAlign = BlockAlign::None;
  uint8_t borderEdges = 0;  // CssStyle::BORDER_* edge mask; vertical text draws them solid
  uint8_t fontSlot = 0;     // font-family as a bookfonts slot; 0 = not set
  std::optional<CssWhiteSpace> whiteSpace;
  std::optional<CssListStyleType> listType;
  std::optional<bool> bold;

  static VerticalBlockStyle of(const CssStyle& css);
};
