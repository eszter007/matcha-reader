#pragma once

#include <string_view>

#include "ParserRules.h"
#include "css/CssParser.h"

// The book's CSS for the elements of a chapter as they open and close, for both layouts.
class ElementStyles {
 public:
  // `rules` can be null: then only style="" counts. Without embeddedStyle only font-family counts, which says what
  // each publisher font draws.
  ElementStyles(const CssParser* rules, const bool embeddedStyle) : rules_(rules), embeddedStyle_(embeddedStyle) {}

  void setRules(const CssParser* rules, const bool embeddedStyle) {
    rules_ = rules;
    embeddedStyle_ = embeddedStyle;
  }

  // Call open() for each element, setClasses() before its style is asked for, and close() at its end.
  void open(const char* tag) { path_.push(tag); }
  void setClasses(const std::string_view classes) { path_.setTopClasses(classes); }
  void close() { path_.pop(); }
  [[nodiscard]] size_t depth() const { return path_.depth(); }

  // The style of the element opened last: the rules for it, then its style="".
  [[nodiscard]] CssStyle resolve(const char* tag, const std::string_view classes,
                                 const std::string_view declarations) const {
    CssStyle style;
    if (rules_) style = rules_->resolveStyle(tag, classes, &path_);
    if (!declarations.empty()) {
      CssStyle own = CssParser::parseInlineStyle(declarations);
      if (own.marginTop.unit == CssUnit::Auto) own.marginTop = CssLength{};  // as in a plain rule, see resolveStyle()
      style.applyOver(own);
    }
    if (!embeddedStyle_) style = style.fontFamilyOnly();
    if (parser_rules::isRootFontSize(tag)) style.defined.fontSize = 0;
    return style;
  }

  // The font-size of the element's ::first-letter rule. False when it has none.
  bool firstLetterFontSize(const std::string_view tag, const std::string_view classes, CssLength& out) const {
    return rules_ && embeddedStyle_ && rules_->resolveFirstLetterFontSize(tag, classes, &path_, out);
  }

  // Whether ::before or ::after can add space.
  [[nodiscard]] bool hasContentSpace() const { return rules_ && embeddedStyle_ && rules_->hasContentRules(); }

  // The rules for the element's ::before or ::after (CssSelector::BEFORE_PSEUDO, AFTER_PSEUDO).
  [[nodiscard]] CssStyle contentStyle(const std::string_view tag, const std::string_view classes,
                                      const std::string_view pseudo) const {
    if (!hasContentSpace()) return CssStyle();
    return rules_->resolveStyle(tag, classes, &path_, pseudo);
  }

 private:
  const CssParser* rules_;
  bool embeddedStyle_;
  CssElementPath path_;
};
