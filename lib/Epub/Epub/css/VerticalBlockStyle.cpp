#include "VerticalBlockStyle.h"

#include <algorithm>

#include "../BookFontMap.h"
#include "../ReaderFontScale.h"

VerticalBlockStyle VerticalBlockStyle::of(const CssStyle& css) {
  // A length in another unit counts as 0.
  const auto emOf = [](const CssLength& l) { return l.unit == CssUnit::Em || l.unit == CssUnit::Rem ? l.value : 0.0f; };
  VerticalBlockStyle vs;
  if (css.defined.marginTop) {
    vs.startEm = std::max(0.0f, emOf(css.marginTop));
    if (css.marginTop.unit == CssUnit::Auto) {
      const bool autoFoot = css.defined.marginBottom && css.marginBottom.unit == CssUnit::Auto;
      vs.blockAlign = autoFoot ? BlockAlign::Center : BlockAlign::End;
    }
  }
  if (css.defined.marginRight) vs.beforeEm = std::max(0.0f, emOf(css.marginRight));
  if (css.defined.marginLeft) vs.afterEm = std::max(0.0f, emOf(css.marginLeft));
  if (css.defined.textIndent) {
    float indent = emOf(css.textIndent);
    if (indent < 0) indent = css.defined.paddingTop ? -std::max(0.0f, emOf(css.paddingTop)) : 0.0f;
    vs.indentEm = indent;
  }
  if (css.defined.textAlign) {
    vs.alignSet = true;
    vs.alignCenter = css.textAlign == CssTextAlign::Center;
    vs.alignEnd = css.textAlign == CssTextAlign::Right;
  }
  vs.hidden = css.defined.display && css.display == CssDisplay::None;
  vs.ownLines = css.isDisplayBlock();
  vs.superscript = cssIsSuperscript(css);
  if (css.defined.border) vs.borderEdges = CssStyle::edgeMaskOf(css.borderEdges);
  if (const float scale = cssFontSizeScale(css); scale > 0) {
    vs.fontScale = scale;
    vs.fontScaleOfParent = cssFontSizeIsParentRelative(css);
  }
  if (css.defined.fontFamily) vs.fontSlot = bookfonts::slotForFamily(css.fontFamilyKey);
  if (css.hasListStyleType()) vs.listType = css.listStyleType;
  if (css.hasWhiteSpace()) vs.whiteSpace = css.whiteSpace();
  if (css.hasFontWeight() && css.fontWeight != CssFontWeight::Inherit) vs.bold = css.fontWeight == CssFontWeight::Bold;
  return vs;
}
